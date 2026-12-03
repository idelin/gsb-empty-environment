#include "tacacs/tacacs.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <limits>
#include <utility>

namespace tacacs {
namespace {

std::uint16_t read_be16(const Bytes& data, std::size_t offset) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[offset]) << 8U) |
        static_cast<std::uint16_t>(data[offset + 1]));
}

std::uint32_t read_be32(const Bytes& data, std::size_t offset) {
    return (static_cast<std::uint32_t>(data[offset]) << 24U) |
           (static_cast<std::uint32_t>(data[offset + 1]) << 16U) |
           (static_cast<std::uint32_t>(data[offset + 2]) << 8U) |
           static_cast<std::uint32_t>(data[offset + 3]);
}

void append_be16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8U));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void append_be32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24U));
    out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void append_text(Bytes& out, const std::string& text) {
    out.insert(out.end(), text.begin(), text.end());
}

std::uint8_t ascii_lower(std::uint8_t value) {
    if (value >= static_cast<std::uint8_t>('A') &&
        value <= static_cast<std::uint8_t>('Z')) {
        return static_cast<std::uint8_t>(value + ('a' - 'A'));
    }
    return value;
}

std::string lower_copy(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (char ch : text) {
        result.push_back(static_cast<char>(
            ascii_lower(static_cast<std::uint8_t>(ch))));
    }
    return result;
}

std::string trim_ascii(std::string_view text) {
    std::size_t first = 0;
    while (first < text.size() &&
           (text[first] == ' ' || text[first] == '\t')) {
        ++first;
    }
    std::size_t last = text.size();
    while (last > first &&
           (text[last - 1] == ' ' || text[last - 1] == '\t')) {
        --last;
    }
    return std::string(text.substr(first, last - first));
}

bool has_control_character(std::string_view text) {
    for (char ch : text) {
        const auto value = static_cast<std::uint8_t>(ch);
        if (value < 0x20U || value == 0x7FU) {
            return true;
        }
    }
    return false;
}

std::string canonical_arg_key(std::string_view key) {
    std::string result = lower_copy(trim_ascii(key));
    for (char& ch : result) {
        if (ch == '_') {
            ch = '-';
        }
    }
    return result;
}

bool is_privilege_key(std::string_view key) {
    const std::string canonical = canonical_arg_key(key);
    return canonical == "priv-lvl" || canonical == "priv-level";
}

bool is_command_key(std::string_view key) {
    return canonical_arg_key(key) == "cmd";
}

bool is_command_arg_key(std::string_view key) {
    const std::string canonical = canonical_arg_key(key);
    return canonical == "cmd-arg" || canonical == "cmd-argument";
}

Status validate_text_field(
    std::string_view value,
    std::size_t max_length,
    const char* field_name) {
    if (value.size() > max_length) {
        return Status::fail(
            ErrorCode::FieldTooLong,
            std::string(field_name) + " exceeds policy limit");
    }
    if (has_control_character(value)) {
        return Status::fail(
            ErrorCode::ControlCharacter,
            std::string(field_name) + " contains a control character");
    }
    return Status::ok();
}

bool parse_privilege_value(std::string_view text, std::uint8_t& level) {
    const std::string trimmed = trim_ascii(text);
    if (trimmed.empty() || trimmed.size() > 3) {
        return false;
    }
    unsigned int value = 0;
    for (char ch : trimmed) {
        if (ch < '0' || ch > '9') {
            return false;
        }
        value = value * 10U + static_cast<unsigned int>(ch - '0');
    }
    if (value > 15U) {
        return false;
    }
    level = static_cast<std::uint8_t>(value);
    return true;
}

std::uint32_t rotate_left(std::uint32_t value, std::uint32_t count) {
    return (value << count) | (value >> (32U - count));
}

}  // namespace

Status Status::ok() noexcept {
    return Status{};
}

Status Status::fail(ErrorCode code, std::string detail) {
    Status result;
    result.code = code;
    result.detail = std::move(detail);
    return result;
}

Bytes md5_hash(const Bytes& input) {
    static constexpr std::array<std::uint32_t, 64> kTable = {
        0xd76aa478U, 0xe8c7b756U, 0x242070dbU, 0xc1bdceeeU,
        0xf57c0fafU, 0x4787c62aU, 0xa8304613U, 0xfd469501U,
        0x698098d8U, 0x8b44f7afU, 0xffff5bb1U, 0x895cd7beU,
        0x6b901122U, 0xfd987193U, 0xa679438eU, 0x49b40821U,
        0xf61e2562U, 0xc040b340U, 0x265e5a51U, 0xe9b6c7aaU,
        0xd62f105dU, 0x02441453U, 0xd8a1e681U, 0xe7d3fbc8U,
        0x21e1cde6U, 0xc33707d6U, 0xf4d50d87U, 0x455a14edU,
        0xa9e3e905U, 0xfcefa3f8U, 0x676f02d9U, 0x8d2a4c8aU,
        0xfffa3942U, 0x8771f681U, 0x6d9d6122U, 0xfde5380cU,
        0xa4beea44U, 0x4bdecfa9U, 0xf6bb4b60U, 0xbebfbc70U,
        0x289b7ec6U, 0xeaa127faU, 0xd4ef3085U, 0x04881d05U,
        0xd9d4d039U, 0xe6db99e5U, 0x1fa27cf8U, 0xc4ac5665U,
        0xf4292244U, 0x432aff97U, 0xab9423a7U, 0xfc93a039U,
        0x655b59c3U, 0x8f0ccc92U, 0xffeff47dU, 0x85845dd1U,
        0x6fa87e4fU, 0xfe2ce6e0U, 0xa3014314U, 0x4e0811a1U,
        0xf7537e82U, 0xbd3af235U, 0x2ad7d2bbU, 0xeb86d391U};
    static constexpr std::array<std::uint32_t, 64> kShift = {
        7U, 12U, 17U, 22U, 7U, 12U, 17U, 22U,
        7U, 12U, 17U, 22U, 7U, 12U, 17U, 22U,
        5U, 9U, 14U, 20U, 5U, 9U, 14U, 20U,
        5U, 9U, 14U, 20U, 5U, 9U, 14U, 20U,
        4U, 11U, 16U, 23U, 4U, 11U, 16U, 23U,
        4U, 11U, 16U, 23U, 4U, 11U, 16U, 23U,
        6U, 10U, 15U, 21U, 6U, 10U, 15U, 21U,
        6U, 10U, 15U, 21U, 6U, 10U, 15U, 21U};

    Bytes padded = input;
    const std::uint64_t original_bits =
        static_cast<std::uint64_t>(input.size()) * 8U;
    padded.push_back(0x80U);
    while ((padded.size() % 64U) != 56U) {
        padded.push_back(0x00U);
    }
    for (std::uint32_t index = 0; index < 8U; ++index) {
        padded.push_back(static_cast<std::uint8_t>(
            (original_bits >> (8U * index)) & 0xFFU));
    }

    std::uint32_t state_a = 0x67452301U;
    std::uint32_t state_b = 0xefcdab89U;
    std::uint32_t state_c = 0x98badcfeU;
    std::uint32_t state_d = 0x10325476U;

    for (std::size_t offset = 0; offset < padded.size(); offset += 64U) {
        std::array<std::uint32_t, 16> words{};
        for (std::size_t index = 0; index < words.size(); ++index) {
            const std::size_t pos = offset + index * 4U;
            words[index] =
                static_cast<std::uint32_t>(padded[pos]) |
                (static_cast<std::uint32_t>(padded[pos + 1]) << 8U) |
                (static_cast<std::uint32_t>(padded[pos + 2]) << 16U) |
                (static_cast<std::uint32_t>(padded[pos + 3]) << 24U);
        }

        std::uint32_t a = state_a;
        std::uint32_t b = state_b;
        std::uint32_t c = state_c;
        std::uint32_t d = state_d;

        for (std::uint32_t index = 0; index < 64U; ++index) {
            std::uint32_t f = 0;
            std::uint32_t g = 0;
            if (index < 16U) {
                f = (b & c) | ((~b) & d);
                g = index;
            } else if (index < 32U) {
                f = (d & b) | ((~d) & c);
                g = (5U * index + 1U) % 16U;
            } else if (index < 48U) {
                f = b ^ c ^ d;
                g = (3U * index + 5U) % 16U;
            } else {
                f = c ^ (b | (~d));
                g = (7U * index) % 16U;
            }
            const std::uint32_t next_d = c;
            c = b;
            b = b + rotate_left(
                         a + f + kTable[index] + words[g],
                         kShift[index]);
            a = d;
            d = next_d;
        }

        state_a += a;
        state_b += b;
        state_c += c;
        state_d += d;
    }

    Bytes digest;
    digest.reserve(16);
    for (std::uint32_t word : {state_a, state_b, state_c, state_d}) {
        for (std::uint32_t index = 0; index < 4U; ++index) {
            digest.push_back(static_cast<std::uint8_t>(
                (word >> (8U * index)) & 0xFFU));
        }
    }
    return digest;
}

ParseResult<Header> parse_header(
    const Bytes& packet,
    const HeaderLimits& limits,
    HeaderRole role) {
    if (packet.size() < kHeaderSize) {
        return {{}, Status::fail(
                          ErrorCode::TruncatedHeader,
                          "packet is shorter than the 12-byte header")};
    }

    Header header;
    const std::uint8_t raw_version = packet[0];
    header.major_version = static_cast<std::uint8_t>(raw_version >> 4U);
    header.minor_version = static_cast<std::uint8_t>(raw_version & 0x0FU);
    const std::uint8_t raw_type = packet[1];
    header.seq_no = packet[2];
    header.flags = packet[3];
    header.session_id = read_be32(packet, 4);
    header.length = read_be32(packet, 8);

    if (header.major_version != kMajorVersion) {
        return {{}, Status::fail(
                          ErrorCode::InvalidMajorVersion,
                          "TACACS+ major version must be 0xC")};
    }
    if (header.minor_version != kMinorVersionZero &&
        header.minor_version != kMinorVersionOne) {
        return {{}, Status::fail(
                          ErrorCode::InvalidMinorVersion,
                          "TACACS+ minor version must be 0 or 1")};
    }
    if (raw_type < static_cast<std::uint8_t>(MessageType::Authen) ||
        raw_type > static_cast<std::uint8_t>(MessageType::Acct)) {
        return {{}, Status::fail(
                          ErrorCode::InvalidMessageType,
                          "unknown TACACS+ message type")};
    }
    header.type = static_cast<MessageType>(raw_type);

    if (header.seq_no == 0) {
        return {{}, Status::fail(
                          ErrorCode::InvalidSequence,
                          "sequence number zero is not valid")};
    }
    const bool client_parity = (header.seq_no & 0x01U) != 0U;
    if ((role == HeaderRole::ClientRequest && !client_parity) ||
        (role == HeaderRole::ServerReply && client_parity)) {
        return {{}, Status::fail(
                          ErrorCode::InvalidSequence,
                          role == HeaderRole::ClientRequest
                              ? "client request sequence number must be odd"
                              : "server reply sequence number must be even")};
    }

    if ((header.flags & static_cast<std::uint8_t>(~kKnownHeaderFlags)) != 0U) {
        return {{}, Status::fail(
                          ErrorCode::ReservedHeaderFlag,
                          "undefined TACACS+ header flag bits are set")};
    }
    if (!limits.allow_unencrypted &&
        (header.flags & kUnencryptedFlag) != 0U) {
        return {{}, Status::fail(
                          ErrorCode::PlaintextForbidden,
                          "plaintext TACACS+ downgrade is forbidden by policy")};
    }
    if (header.session_id == 0) {
        return {{}, Status::fail(
                          ErrorCode::ZeroSessionId,
                          "session_id must be non-zero")};
    }

    if (static_cast<std::uint64_t>(header.length) > limits.max_body_length) {
        return {{}, Status::fail(
                          ErrorCode::PayloadTooLarge,
                          "packet body exceeds policy limit")};
    }
    const std::size_t actual_body_length = packet.size() - kHeaderSize;
    if (header.length != actual_body_length) {
        return {{}, Status::fail(
                          ErrorCode::LengthMismatch,
                          "header length does not exactly match packet body")};
    }

    return {header, Status::ok()};
}

BytesResult encode_header(const Header& header) {
    if (header.major_version != kMajorVersion) {
        return {{}, Status::fail(
                          ErrorCode::InvalidMajorVersion,
                          "TACACS+ major version must be 0xC")};
    }
    if (header.minor_version != kMinorVersionZero &&
        header.minor_version != kMinorVersionOne) {
        return {{}, Status::fail(
                          ErrorCode::InvalidMinorVersion,
                          "TACACS+ minor version must be 0 or 1")};
    }
    if (static_cast<std::uint8_t>(header.type) <
            static_cast<std::uint8_t>(MessageType::Authen) ||
        static_cast<std::uint8_t>(header.type) >
            static_cast<std::uint8_t>(MessageType::Acct)) {
        return {{}, Status::fail(
                          ErrorCode::InvalidMessageType,
                          "unknown TACACS+ message type")};
    }
    if (header.seq_no == 0) {
        return {{}, Status::fail(
                          ErrorCode::InvalidSequence,
                          "sequence number zero is not valid")};
    }
    if ((header.flags & static_cast<std::uint8_t>(~kKnownHeaderFlags)) != 0U) {
        return {{}, Status::fail(
                          ErrorCode::ReservedHeaderFlag,
                          "undefined TACACS+ header flag bits are set")};
    }
    if (header.session_id == 0) {
        return {{}, Status::fail(
                          ErrorCode::ZeroSessionId,
                          "session_id must be non-zero")};
    }

    Bytes packet;
    packet.reserve(kHeaderSize);
    packet.push_back(header.version_byte());
    packet.push_back(static_cast<std::uint8_t>(header.type));
    packet.push_back(header.seq_no);
    packet.push_back(header.flags);
    append_be32(packet, header.session_id);
    append_be32(packet, header.length);
    return {packet, Status::ok()};
}

BytesResult tacacs_crypt(
    const Header& header,
    const Bytes& shared_secret,
    const HashFunction& hash,
    const Bytes& input) {
    if (header.major_version != kMajorVersion) {
        return {{}, Status::fail(
                          ErrorCode::InvalidMajorVersion,
                          "TACACS+ major version must be 0xC")};
    }
    if (header.minor_version != kMinorVersionZero &&
        header.minor_version != kMinorVersionOne) {
        return {{}, Status::fail(
                          ErrorCode::InvalidMinorVersion,
                          "TACACS+ minor version must be 0 or 1")};
    }
    if (shared_secret.empty()) {
        return {{}, Status::fail(
                          ErrorCode::EmptySecret,
                          "TACACS+ shared secret must not be empty")};
    }
    if (!hash) {
        return {{}, Status::fail(
                          ErrorCode::HashUnavailable,
                          "TACACS+ hash callback is not configured")};
    }
    if (header.session_id == 0) {
        return {{}, Status::fail(
                          ErrorCode::ZeroSessionId,
                          "session_id must be non-zero")};
    }
    if (header.seq_no == 0) {
        return {{}, Status::fail(
                          ErrorCode::InvalidSequence,
                          "sequence number zero is not valid")};
    }

    Bytes prefix;
    prefix.reserve(shared_secret.size() + 6U);
    append_be32(prefix, header.session_id);
    prefix.insert(prefix.end(), shared_secret.begin(), shared_secret.end());
    prefix.push_back(header.version_byte());
    prefix.push_back(header.seq_no);

    Bytes output;
    output.reserve(input.size());
    Bytes previous_pad;
    for (std::size_t offset = 0; offset < input.size(); offset += 16U) {
        Bytes material = prefix;
        if (!previous_pad.empty()) {
            material.insert(
                material.end(), previous_pad.begin(), previous_pad.end());
        }
        Bytes pad = hash(material);
        if (pad.size() != 16U) {
            return {{}, Status::fail(
                              ErrorCode::InvalidHashOutput,
                              "hash callback must return exactly 16 bytes")};
        }
        previous_pad = pad;
        const std::size_t remaining = std::min<std::size_t>(
            16U, input.size() - offset);
        for (std::size_t index = 0; index < remaining; ++index) {
            output.push_back(static_cast<std::uint8_t>(
                input[offset + index] ^ pad[index]));
        }
    }
    return {output, Status::ok()};
}

SessionTracker::SessionTracker(std::size_t max_remembered_sessions)
    : max_sessions_(max_remembered_sessions) {}

SessionAdmitResult SessionTracker::admit(
    std::uint32_t session_id,
    std::uint8_t client_seq_no) {
    if (session_id == 0) {
        return {
            SessionAdmission::NewSession,
            Status::fail(
                ErrorCode::ZeroSessionId, "session_id must be non-zero")};
    }
    if (client_seq_no == 0 || (client_seq_no & 0x01U) == 0U) {
        return {
            SessionAdmission::NewSession,
            Status::fail(
                ErrorCode::InvalidSequence,
                "client request sequence number must be odd and non-zero")};
    }

    auto existing = sessions_.find(session_id);
    if (existing != sessions_.end()) {
        if (!existing->second.active) {
            return {
                SessionAdmission::NewSession,
                Status::fail(
                    ErrorCode::DuplicateSession,
                    "session_id has already been used or terminated")};
        }
        if (client_seq_no != existing->second.next_seq_no) {
            existing->second.active = false;
            return {
                SessionAdmission::NewSession,
                Status::fail(
                    ErrorCode::SequenceOutOfOrder,
                    "client sequence number is out of order or replayed")};
        }
        if (client_seq_no == 0xFFU) {
            existing->second.active = false;
            return {
                SessionAdmission::NewSession,
                Status::fail(
                    ErrorCode::SequenceWrap,
                    "sequence number reached 0xFF; session terminated to "
                    "prevent keystream reuse")};
        }
        existing->second.next_seq_no =
            static_cast<std::uint8_t>(client_seq_no + 2U);
        return {SessionAdmission::ContinuingSession, Status::ok()};
    }

    if (client_seq_no != 1U) {
        return {
            SessionAdmission::NewSession,
            Status::fail(
                ErrorCode::SequenceOutOfOrder,
                "a new TACACS+ session must start at sequence number 1")};
    }

    if (sessions_.size() >= max_sessions_) {
        bool removed = false;
        for (auto it = insertion_order_.begin();
             it != insertion_order_.end(); ++it) {
            const auto session = sessions_.find(*it);
            if (session != sessions_.end() && !session->second.active) {
                sessions_.erase(session);
                insertion_order_.erase(it);
                removed = true;
                break;
            }
        }
        if (!removed) {
            return {
                SessionAdmission::NewSession,
                Status::fail(
                    ErrorCode::SessionCapacity,
                    "session replay cache is full of active sessions")};
        }
    }

    sessions_.emplace(
        session_id, Entry{static_cast<std::uint8_t>(3U), true});
    insertion_order_.push_back(session_id);
    return {SessionAdmission::NewSession, Status::ok()};
}

Status SessionTracker::finish(std::uint32_t session_id) {
    auto session = sessions_.find(session_id);
    if (session == sessions_.end()) {
        return Status::fail(
            ErrorCode::SessionNotFound, "session_id is not tracked");
    }
    session->second.active = false;
    return Status::ok();
}

bool SessionTracker::knows(std::uint32_t session_id) const {
    return sessions_.find(session_id) != sessions_.end();
}

std::size_t SessionTracker::size() const noexcept {
    return sessions_.size();
}

void SessionTracker::clear() noexcept {
    sessions_.clear();
    insertion_order_.clear();
}

namespace {

ParseResult<AuthorArgument> parse_argument(std::string_view raw) {
    if (raw.empty()) {
        return {{}, Status::fail(
                          ErrorCode::InvalidArgument,
                          "authorization argument is empty")};
    }
    std::size_t separator = std::string_view::npos;
    for (std::size_t index = 0; index < raw.size(); ++index) {
        if (raw[index] == '=' || raw[index] == '*') {
            separator = index;
            break;
        }
    }
    if (separator == std::string_view::npos) {
        return {{}, Status::fail(
                          ErrorCode::InvalidArgument,
                          "authorization argument lacks '=' or '*' separator")};
    }
    if (has_control_character(raw)) {
        return {{}, Status::fail(
                          ErrorCode::ControlCharacter,
                          "authorization argument contains a control character")};
    }

    AuthorArgument argument;
    argument.key = trim_ascii(raw.substr(0, separator));
    argument.value = std::string(raw.substr(separator + 1));
    argument.optional = raw[separator] == '*';
    argument.raw = std::string(raw);
    if (argument.key.empty()) {
        return {{}, Status::fail(
                          ErrorCode::InvalidArgument,
                          "authorization argument key is empty")};
    }
    return {argument, Status::ok()};
}

Status parse_argument_list(
    const std::vector<std::string>& raws,
    std::vector<AuthorArgument>& output,
    bool enforce_security_keys) {
    bool seen_command = false;
    bool seen_privilege = false;
    for (const std::string& raw : raws) {
        auto parsed = parse_argument(raw);
        if (!parsed) {
            return parsed.status;
        }
        if (enforce_security_keys) {
            if (is_command_key(parsed.value.key)) {
                if (seen_command) {
                    return Status::fail(
                        ErrorCode::DuplicateCommandKey,
                        "duplicate 'cmd' authorization argument");
                }
                seen_command = true;
            }
            if (is_privilege_key(parsed.value.key)) {
                if (seen_privilege) {
                    return Status::fail(
                        ErrorCode::DuplicatePrivilegeKey,
                        "duplicate privilege-level authorization argument");
                }
                seen_privilege = true;
            }
        }
        output.push_back(std::move(parsed.value));
    }
    return Status::ok();
}

std::string render_argument(const AuthorArgument& argument) {
    std::string raw = argument.key;
    raw.push_back(argument.optional ? '*' : '=');
    raw += argument.value;
    return raw;
}

Status validate_argument_for_encoding(
    const AuthorArgument& argument,
    std::size_t max_field_length,
    std::size_t& raw_length) {
    if (argument.key.empty()) {
        return Status::fail(
            ErrorCode::InvalidArgument,
            "authorization argument key must not be empty");
    }
    const std::string raw = render_argument(argument);
    const Status key_status =
        validate_text_field(argument.key, max_field_length, "argument key");
    if (!key_status) {
        return key_status;
    }
    if (has_control_character(argument.value)) {
        return Status::fail(
            ErrorCode::ControlCharacter,
            "authorization argument contains a control character");
    }
    if (raw.size() > max_field_length || raw.size() > 0xFFU) {
        return Status::fail(
            ErrorCode::FieldTooLong,
            "authorization argument exceeds the one-byte length limit");
    }
    raw_length = raw.size();
    return Status::ok();
}

bool is_known_authen_status(std::uint8_t value) {
    switch (value) {
        case static_cast<std::uint8_t>(AuthenStatus::Pass):
        case static_cast<std::uint8_t>(AuthenStatus::Fail):
        case static_cast<std::uint8_t>(AuthenStatus::GetData):
        case static_cast<std::uint8_t>(AuthenStatus::GetUser):
        case static_cast<std::uint8_t>(AuthenStatus::GetPass):
        case static_cast<std::uint8_t>(AuthenStatus::Restart):
        case static_cast<std::uint8_t>(AuthenStatus::Error):
        case static_cast<std::uint8_t>(AuthenStatus::Follow):
            return true;
        default:
            return false;
    }
}

bool is_known_author_status(std::uint8_t value) {
    switch (value) {
        case static_cast<std::uint8_t>(AuthorStatus::PassAdd):
        case static_cast<std::uint8_t>(AuthorStatus::PassReplace):
        case static_cast<std::uint8_t>(AuthorStatus::Fail):
        case static_cast<std::uint8_t>(AuthorStatus::Error):
        case static_cast<std::uint8_t>(AuthorStatus::Follow):
            return true;
        default:
            return false;
    }
}

bool is_known_acct_status(std::uint8_t value) {
    switch (value) {
        case static_cast<std::uint8_t>(AcctStatus::Success):
        case static_cast<std::uint8_t>(AcctStatus::Error):
        case static_cast<std::uint8_t>(AcctStatus::Follow):
            return true;
        default:
            return false;
    }
}

Status read_raw_argument_block(
    const Bytes& body,
    std::size_t length_table_cursor,
    std::size_t arg_count,
    std::size_t& argument_cursor,
    const ParseLimits& limits,
    std::vector<std::string>& raw_args) {
    for (std::size_t index = 0; index < arg_count; ++index) {
        if (length_table_cursor >= body.size()) {
            return Status::fail(
                ErrorCode::LengthFieldsMismatch,
                "argument length table exceeds packet body");
        }
        const std::size_t length = body[length_table_cursor++];
        if (length > limits.max_field_length) {
            return Status::fail(
                ErrorCode::FieldTooLong,
                "authorization argument exceeds policy limit");
        }
        if (argument_cursor + length > body.size()) {
            return Status::fail(
                ErrorCode::LengthFieldsMismatch,
                "authorization argument exceeds packet body");
        }
        std::string raw(
            body.begin() + static_cast<std::ptrdiff_t>(argument_cursor),
            body.begin() +
                static_cast<std::ptrdiff_t>(argument_cursor + length));
        raw_args.push_back(std::move(raw));
        argument_cursor += length;
    }
    return Status::ok();
}

}  // namespace

ParseResult<AuthenStart> parse_authen_start(
    const Bytes& body,
    const ParseLimits& limits) {
    if (body.size() < 8U) {
        return {{}, Status::fail(
                          ErrorCode::MalformedBody,
                          "authentication START body is truncated")};
    }
    const std::size_t user_len = body[4];
    const std::size_t port_len = body[5];
    const std::size_t rem_addr_len = body[6];
    const std::size_t data_len = body[7];
    const std::size_t variable_total =
        user_len + port_len + rem_addr_len + data_len;
    if (8U + variable_total != body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "authentication START length fields do not exactly "
                          "match the body")};
    }
    if (user_len > limits.max_field_length ||
        port_len > limits.max_field_length ||
        rem_addr_len > limits.max_field_length ||
        data_len > limits.max_field_length) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authentication START field exceeds policy limit")};
    }
    if (body[1] > 15U) {
        return {{}, Status::fail(
                          ErrorCode::InvalidPrivilege,
                          "authentication priv_lvl must be in 0..15")};
    }

    AuthenStart start;
    start.action = body[0];
    start.priv_lvl = body[1];
    start.authen_type = body[2];
    start.authen_service = body[3];
    std::size_t cursor = 8U;
    start.user.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() + static_cast<std::ptrdiff_t>(cursor + user_len));
    cursor += user_len;
    start.port.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() + static_cast<std::ptrdiff_t>(cursor + port_len));
    cursor += port_len;
    start.rem_addr.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() + static_cast<std::ptrdiff_t>(cursor + rem_addr_len));
    cursor += rem_addr_len;
    start.data.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() + static_cast<std::ptrdiff_t>(cursor + data_len));

    Status status = validate_text_field(
        start.user, limits.max_field_length, "authentication user");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        start.port, limits.max_field_length, "authentication port");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        start.rem_addr, limits.max_field_length, "authentication rem_addr");
    if (!status) {
        return {{}, status};
    }
    if (start.data.size() > limits.max_field_length) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authentication data exceeds policy limit")};
    }
    return {start, Status::ok()};
}

ParseResult<AuthenContinue> parse_authen_continue(
    const Bytes& body,
    const ParseLimits& limits) {
    if (body.size() < 5U) {
        return {{}, Status::fail(
                          ErrorCode::MalformedBody,
                          "authentication CONTINUE body is truncated")};
    }
    const std::size_t user_msg_len = read_be16(body, 0);
    const std::size_t data_len = read_be16(body, 2);
    const std::uint8_t flags = body[4];
    if ((flags & static_cast<std::uint8_t>(~kAuthenContinueAbortFlag)) != 0U) {
        return {{}, Status::fail(
                          ErrorCode::MalformedBody,
                          "undefined authentication CONTINUE flags are set")};
    }
    if (5U + user_msg_len + data_len != body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "authentication CONTINUE length fields do not "
                          "exactly match the body")};
    }
    if (user_msg_len > limits.max_field_length ||
        data_len > limits.max_field_length) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authentication CONTINUE field exceeds policy limit")};
    }

    AuthenContinue cont;
    cont.flags = flags;
    cont.user_msg.assign(
        body.begin() + 5,
        body.begin() + static_cast<std::ptrdiff_t>(5U + user_msg_len));
    cont.data.assign(
        body.begin() + static_cast<std::ptrdiff_t>(5U + user_msg_len),
        body.end());
    return {cont, Status::ok()};
}

ParseResult<AuthenReply> parse_authen_reply(
    const Bytes& body,
    const ParseLimits& limits) {
    if (body.size() < 6U) {
        return {{}, Status::fail(
                          ErrorCode::MalformedBody,
                          "authentication REPLY body is truncated")};
    }
    if (!is_known_authen_status(body[0])) {
        return {{}, Status::fail(
                          ErrorCode::InvalidReplyStatus,
                          "unknown authentication REPLY status")};
    }
    if ((body[1] & static_cast<std::uint8_t>(~kAuthenReplyNoEchoFlag)) != 0U) {
        return {{}, Status::fail(
                          ErrorCode::MalformedBody,
                          "undefined authentication REPLY flags are set")};
    }
    const std::size_t server_msg_len = read_be16(body, 2);
    const std::size_t data_len = read_be16(body, 4);
    if (6U + server_msg_len + data_len != body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "authentication REPLY length fields do not exactly "
                          "match the body")};
    }
    if (server_msg_len > limits.max_field_length ||
        data_len > limits.max_field_length) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authentication REPLY field exceeds policy limit")};
    }

    AuthenReply reply;
    reply.status = static_cast<AuthenStatus>(body[0]);
    reply.flags = body[1];
    reply.server_msg.assign(
        body.begin() + 6,
        body.begin() + static_cast<std::ptrdiff_t>(6U + server_msg_len));
    reply.data.assign(
        body.begin() + static_cast<std::ptrdiff_t>(6U + server_msg_len),
        body.end());
    return {reply, Status::ok()};
}

BytesResult encode_authen_start(
    const AuthenStart& start,
    const ParseLimits& limits) {
    if (start.priv_lvl > 15U) {
        return {{}, Status::fail(
                          ErrorCode::InvalidPrivilege,
                          "authentication priv_lvl must be in 0..15")};
    }
    if (start.user.size() > 0xFFU || start.port.size() > 0xFFU ||
        start.rem_addr.size() > 0xFFU || start.data.size() > 0xFFU) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authentication START fields are limited to one byte")};
    }
    Status status = validate_text_field(
        start.user, limits.max_field_length, "authentication user");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        start.port, limits.max_field_length, "authentication port");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        start.rem_addr, limits.max_field_length, "authentication rem_addr");
    if (!status) {
        return {{}, status};
    }
    if (start.data.size() > limits.max_field_length) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authentication data exceeds policy limit")};
    }

    Bytes body;
    body.reserve(8U + start.user.size() + start.port.size() +
                 start.rem_addr.size() + start.data.size());
    body.push_back(start.action);
    body.push_back(start.priv_lvl);
    body.push_back(start.authen_type);
    body.push_back(start.authen_service);
    body.push_back(static_cast<std::uint8_t>(start.user.size()));
    body.push_back(static_cast<std::uint8_t>(start.port.size()));
    body.push_back(static_cast<std::uint8_t>(start.rem_addr.size()));
    body.push_back(static_cast<std::uint8_t>(start.data.size()));
    append_text(body, start.user);
    append_text(body, start.port);
    append_text(body, start.rem_addr);
    append_text(body, start.data);
    return {body, Status::ok()};
}

BytesResult encode_authen_continue(
    const AuthenContinue& cont,
    const ParseLimits& limits) {
    if ((cont.flags & static_cast<std::uint8_t>(~kAuthenContinueAbortFlag)) !=
        0U) {
        return {{}, Status::fail(
                          ErrorCode::MalformedBody,
                          "undefined authentication CONTINUE flags are set")};
    }
    if (cont.user_msg.size() > 0xFFFFU || cont.data.size() > 0xFFFFU) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authentication CONTINUE field exceeds 16-bit length")};
    }
    if (cont.user_msg.size() > limits.max_field_length ||
        cont.data.size() > limits.max_field_length) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authentication CONTINUE field exceeds policy limit")};
    }
    Bytes body;
    body.reserve(5U + cont.user_msg.size() + cont.data.size());
    append_be16(body, static_cast<std::uint16_t>(cont.user_msg.size()));
    append_be16(body, static_cast<std::uint16_t>(cont.data.size()));
    body.push_back(cont.flags);
    append_text(body, cont.user_msg);
    append_text(body, cont.data);
    return {body, Status::ok()};
}

BytesResult encode_authen_reply(
    const AuthenReply& reply,
    const ParseLimits& limits) {
    if (!is_known_authen_status(static_cast<std::uint8_t>(reply.status))) {
        return {{}, Status::fail(
                          ErrorCode::InvalidReplyStatus,
                          "unknown authentication REPLY status")};
    }
    if ((reply.flags & static_cast<std::uint8_t>(~kAuthenReplyNoEchoFlag)) !=
        0U) {
        return {{}, Status::fail(
                          ErrorCode::MalformedBody,
                          "undefined authentication REPLY flags are set")};
    }
    if (reply.server_msg.size() > 0xFFFFU || reply.data.size() > 0xFFFFU) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authentication REPLY field exceeds 16-bit length")};
    }
    if (reply.server_msg.size() > limits.max_field_length ||
        reply.data.size() > limits.max_field_length) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authentication REPLY field exceeds policy limit")};
    }
    Bytes body;
    body.reserve(6U + reply.server_msg.size() + reply.data.size());
    body.push_back(static_cast<std::uint8_t>(reply.status));
    body.push_back(reply.flags);
    append_be16(body, static_cast<std::uint16_t>(reply.server_msg.size()));
    append_be16(body, static_cast<std::uint16_t>(reply.data.size()));
    append_text(body, reply.server_msg);
    append_text(body, reply.data);
    return {body, Status::ok()};
}

ParseResult<AuthorRequest> parse_author_request(
    const Bytes& body,
    const ParseLimits& limits) {
    if (body.size() < 9U) {
        return {{}, Status::fail(
                          ErrorCode::MalformedBody,
                          "authorization REQUEST body is truncated")};
    }
    const std::size_t username_len = body[0];
    const std::size_t user_len = body[5];
    const std::size_t port_len = body[6];
    const std::size_t rem_addr_len = body[7];
    const std::size_t arg_count = body[8];
    if (arg_count > limits.max_arg_count || arg_count > 0xFFU) {
        return {{}, Status::fail(
                          ErrorCode::ArgCountTooLarge,
                          "authorization argument count exceeds policy limit")};
    }
    if (9U + arg_count > body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "authorization argument length table is truncated")};
    }
    if (body[2] > 15U) {
        return {{}, Status::fail(
                          ErrorCode::InvalidPrivilege,
                          "authorization priv_lvl must be in 0..15")};
    }

    std::size_t cursor = 9U + arg_count;
    const std::size_t fixed_total =
        username_len + user_len + port_len + rem_addr_len;
    if (cursor + fixed_total > body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "authorization fixed fields exceed packet body")};
    }

    AuthorRequest request;
    request.username_len = static_cast<std::uint8_t>(username_len);
    request.authen_method = body[1];
    request.priv_lvl = body[2];
    request.authen_type = body[3];
    request.service = body[4];
    request.username.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() + static_cast<std::ptrdiff_t>(cursor + username_len));
    cursor += username_len;
    request.user.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() + static_cast<std::ptrdiff_t>(cursor + user_len));
    cursor += user_len;
    request.port.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() + static_cast<std::ptrdiff_t>(cursor + port_len));
    cursor += port_len;
    request.rem_addr.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() + static_cast<std::ptrdiff_t>(cursor + rem_addr_len));
    cursor += rem_addr_len;

    if (username_len > limits.max_field_length ||
        user_len > limits.max_field_length ||
        port_len > limits.max_field_length ||
        rem_addr_len > limits.max_field_length) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authorization REQUEST field exceeds policy limit")};
    }
    Status status = validate_text_field(
        request.username, limits.max_field_length, "authorization username");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        request.user, limits.max_field_length, "authorization user");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        request.port, limits.max_field_length, "authorization port");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        request.rem_addr,
        limits.max_field_length,
        "authorization rem_addr");
    if (!status) {
        return {{}, status};
    }

    std::vector<std::string> raw_args;
    status = read_raw_argument_block(
        body, 9U, arg_count, cursor, limits, raw_args);
    if (!status) {
        return {{}, status};
    }
    if (cursor != body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "authorization REQUEST length fields do not exactly "
                          "match the body")};
    }
    status = parse_argument_list(raw_args, request.args, true);
    if (!status) {
        return {{}, status};
    }
    return {request, Status::ok()};
}

ParseResult<AuthorReply> parse_author_reply(
    const Bytes& body,
    const ParseLimits& limits) {
    if (body.size() < 4U) {
        return {{}, Status::fail(
                          ErrorCode::MalformedBody,
                          "authorization REPLY body is truncated")};
    }
    if (!is_known_author_status(body[0])) {
        return {{}, Status::fail(
                          ErrorCode::InvalidReplyStatus,
                          "unknown authorization REPLY status")};
    }
    const std::size_t arg_count = body[1];
    const std::size_t server_msg_len = read_be16(body, 2);
    if (arg_count > limits.max_arg_count || arg_count > 0xFFU) {
        return {{}, Status::fail(
                          ErrorCode::ArgCountTooLarge,
                          "authorization REPLY argument count exceeds policy "
                          "limit")};
    }
    if (4U + arg_count > body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "authorization REPLY argument length table is "
                          "truncated")};
    }
    std::size_t cursor = 4U + arg_count;
    if (server_msg_len > limits.max_field_length) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authorization REPLY message exceeds policy limit")};
    }
    if (cursor + server_msg_len > body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "authorization REPLY message exceeds packet body")};
    }

    AuthorReply reply;
    reply.status = static_cast<AuthorStatus>(body[0]);
    reply.server_msg.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() +
            static_cast<std::ptrdiff_t>(cursor + server_msg_len));
    cursor += server_msg_len;

    std::vector<std::string> raw_args;
    Status status = read_raw_argument_block(
        body, 4U, arg_count, cursor, limits, raw_args);
    if (!status) {
        return {{}, status};
    }
    if (cursor != body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "authorization REPLY length fields do not exactly "
                          "match the body")};
    }
    status = parse_argument_list(raw_args, reply.args, false);
    if (!status) {
        return {{}, status};
    }
    return {reply, Status::ok()};
}

BytesResult encode_author_request(
    const AuthorRequest& request,
    const ParseLimits& limits) {
    if (request.priv_lvl > 15U) {
        return {{}, Status::fail(
                          ErrorCode::InvalidPrivilege,
                          "authorization priv_lvl must be in 0..15")};
    }
    if (request.username.size() > 0xFFU || request.user.size() > 0xFFU ||
        request.port.size() > 0xFFU ||
        request.rem_addr.size() > 0xFFU) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authorization REQUEST text fields are limited to "
                          "one byte")};
    }
    Status status = validate_text_field(
        request.username, limits.max_field_length, "authorization username");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        request.user, limits.max_field_length, "authorization user");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        request.port, limits.max_field_length, "authorization port");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        request.rem_addr,
        limits.max_field_length,
        "authorization rem_addr");
    if (!status) {
        return {{}, status};
    }
    if (request.args.size() > 0xFFU ||
        request.args.size() > limits.max_arg_count) {
        return {{}, Status::fail(
                          ErrorCode::ArgCountTooLarge,
                          "authorization argument count exceeds policy limit")};
    }

    std::vector<std::string> raw_args;
    raw_args.reserve(request.args.size());
    for (const AuthorArgument& argument : request.args) {
        std::size_t raw_length = 0;
        status = validate_argument_for_encoding(
            argument, limits.max_field_length, raw_length);
        if (!status) {
            return {{}, status};
        }
        raw_args.push_back(render_argument(argument));
    }

    Bytes body;
    body.reserve(
        9U + raw_args.size() + request.username.size() + request.user.size() +
        request.port.size() + request.rem_addr.size());
    body.push_back(static_cast<std::uint8_t>(request.username.size()));
    body.push_back(request.authen_method);
    body.push_back(request.priv_lvl);
    body.push_back(request.authen_type);
    body.push_back(request.service);
    body.push_back(static_cast<std::uint8_t>(request.user.size()));
    body.push_back(static_cast<std::uint8_t>(request.port.size()));
    body.push_back(static_cast<std::uint8_t>(request.rem_addr.size()));
    body.push_back(static_cast<std::uint8_t>(request.args.size()));
    for (const std::string& raw : raw_args) {
        body.push_back(static_cast<std::uint8_t>(raw.size()));
    }
    append_text(body, request.username);
    append_text(body, request.user);
    append_text(body, request.port);
    append_text(body, request.rem_addr);
    for (const std::string& raw : raw_args) {
        append_text(body, raw);
    }
    return {body, Status::ok()};
}

BytesResult encode_author_reply(
    const AuthorReply& reply,
    const ParseLimits& limits) {
    if (!is_known_author_status(static_cast<std::uint8_t>(reply.status))) {
        return {{}, Status::fail(
                          ErrorCode::InvalidReplyStatus,
                          "unknown authorization REPLY status")};
    }
    if (reply.server_msg.size() > 0xFFFFU) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authorization REPLY message exceeds 16-bit length")};
    }
    if (reply.server_msg.size() > limits.max_field_length) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "authorization REPLY message exceeds policy limit")};
    }
    if (reply.args.size() > 0xFFU ||
        reply.args.size() > limits.max_arg_count) {
        return {{}, Status::fail(
                          ErrorCode::ArgCountTooLarge,
                          "authorization REPLY argument count exceeds policy "
                          "limit")};
    }
    std::vector<std::string> raw_args;
    raw_args.reserve(reply.args.size());
    for (const AuthorArgument& argument : reply.args) {
        std::size_t raw_length = 0;
        Status status = validate_argument_for_encoding(
            argument, limits.max_field_length, raw_length);
        if (!status) {
            return {{}, status};
        }
        raw_args.push_back(render_argument(argument));
    }

    Bytes body;
    body.reserve(
        4U + raw_args.size() + reply.server_msg.size());
    body.push_back(static_cast<std::uint8_t>(reply.status));
    body.push_back(static_cast<std::uint8_t>(reply.args.size()));
    append_be16(body, static_cast<std::uint16_t>(reply.server_msg.size()));
    for (const std::string& raw : raw_args) {
        body.push_back(static_cast<std::uint8_t>(raw.size()));
    }
    append_text(body, reply.server_msg);
    for (const std::string& raw : raw_args) {
        append_text(body, raw);
    }
    return {body, Status::ok()};
}

ParseResult<AcctRequest> parse_acct_request(
    const Bytes& body,
    const ParseLimits& limits) {
    if (body.size() < 9U) {
        return {{}, Status::fail(
                          ErrorCode::MalformedBody,
                          "accounting REQUEST body is truncated")};
    }
    const std::size_t user_len = body[5];
    const std::size_t port_len = body[6];
    const std::size_t rem_addr_len = body[7];
    const std::size_t arg_count = body[8];
    if (arg_count > limits.max_arg_count || arg_count > 0xFFU) {
        return {{}, Status::fail(
                          ErrorCode::ArgCountTooLarge,
                          "accounting argument count exceeds policy limit")};
    }
    if (9U + arg_count > body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "accounting argument length table is truncated")};
    }
    if (body[2] > 15U) {
        return {{}, Status::fail(
                          ErrorCode::InvalidPrivilege,
                          "accounting priv_lvl must be in 0..15")};
    }
    if (user_len > limits.max_field_length ||
        port_len > limits.max_field_length ||
        rem_addr_len > limits.max_field_length) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "accounting REQUEST field exceeds policy limit")};
    }

    std::size_t cursor = 9U + arg_count;
    const std::size_t fixed_total = user_len + port_len + rem_addr_len;
    if (cursor + fixed_total > body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "accounting fixed fields exceed packet body")};
    }
    AcctRequest request;
    request.flags = body[0];
    request.authen_method = body[1];
    request.priv_lvl = body[2];
    request.authen_type = body[3];
    request.authen_service = body[4];
    request.user.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() + static_cast<std::ptrdiff_t>(cursor + user_len));
    cursor += user_len;
    request.port.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() + static_cast<std::ptrdiff_t>(cursor + port_len));
    cursor += port_len;
    request.rem_addr.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() + static_cast<std::ptrdiff_t>(cursor + rem_addr_len));
    cursor += rem_addr_len;

    Status status = validate_text_field(
        request.user, limits.max_field_length, "accounting user");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        request.port, limits.max_field_length, "accounting port");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        request.rem_addr, limits.max_field_length, "accounting rem_addr");
    if (!status) {
        return {{}, status};
    }
    std::vector<std::string> raw_args;
    status = read_raw_argument_block(
        body, 9U, arg_count, cursor, limits, raw_args);
    if (!status) {
        return {{}, status};
    }
    if (cursor != body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "accounting REQUEST length fields do not exactly "
                          "match the body")};
    }
    status = parse_argument_list(raw_args, request.args, false);
    if (!status) {
        return {{}, status};
    }
    return {request, Status::ok()};
}

ParseResult<AcctReply> parse_acct_reply(
    const Bytes& body,
    const ParseLimits& limits) {
    if (body.size() < 6U) {
        return {{}, Status::fail(
                          ErrorCode::MalformedBody,
                          "accounting REPLY body is truncated")};
    }
    if (!is_known_acct_status(body[4])) {
        return {{}, Status::fail(
                          ErrorCode::InvalidReplyStatus,
                          "unknown accounting REPLY status")};
    }
    const std::size_t server_msg_len = read_be16(body, 0);
    const std::size_t data_len = read_be16(body, 2);
    const std::size_t arg_count = body[5];
    if (arg_count > limits.max_arg_count || arg_count > 0xFFU) {
        return {{}, Status::fail(
                          ErrorCode::ArgCountTooLarge,
                          "accounting REPLY argument count exceeds policy limit")};
    }
    if (6U + arg_count > body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "accounting REPLY argument length table is truncated")};
    }
    if (server_msg_len > limits.max_field_length ||
        data_len > limits.max_field_length) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "accounting REPLY field exceeds policy limit")};
    }
    std::size_t cursor = 6U + arg_count;
    if (cursor + server_msg_len + data_len > body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "accounting REPLY fields exceed packet body")};
    }
    AcctReply reply;
    reply.status = static_cast<AcctStatus>(body[4]);
    reply.server_msg.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() +
            static_cast<std::ptrdiff_t>(cursor + server_msg_len));
    cursor += server_msg_len;
    reply.data.assign(
        body.begin() + static_cast<std::ptrdiff_t>(cursor),
        body.begin() + static_cast<std::ptrdiff_t>(cursor + data_len));
    cursor += data_len;
    std::vector<std::string> raw_args;
    Status status = read_raw_argument_block(
        body, 6U, arg_count, cursor, limits, raw_args);
    if (!status) {
        return {{}, status};
    }
    if (cursor != body.size()) {
        return {{}, Status::fail(
                          ErrorCode::LengthFieldsMismatch,
                          "accounting REPLY length fields do not exactly match "
                          "the body")};
    }
    status = parse_argument_list(raw_args, reply.args, false);
    if (!status) {
        return {{}, status};
    }
    return {reply, Status::ok()};
}

BytesResult encode_acct_request(
    const AcctRequest& request,
    const ParseLimits& limits) {
    if (request.priv_lvl > 15U) {
        return {{}, Status::fail(
                          ErrorCode::InvalidPrivilege,
                          "accounting priv_lvl must be in 0..15")};
    }
    if (request.user.size() > 0xFFU || request.port.size() > 0xFFU ||
        request.rem_addr.size() > 0xFFU) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "accounting REQUEST text fields are limited to one "
                          "byte")};
    }
    Status status = validate_text_field(
        request.user, limits.max_field_length, "accounting user");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        request.port, limits.max_field_length, "accounting port");
    if (!status) {
        return {{}, status};
    }
    status = validate_text_field(
        request.rem_addr, limits.max_field_length, "accounting rem_addr");
    if (!status) {
        return {{}, status};
    }
    if (request.args.size() > 0xFFU ||
        request.args.size() > limits.max_arg_count) {
        return {{}, Status::fail(
                          ErrorCode::ArgCountTooLarge,
                          "accounting argument count exceeds policy limit")};
    }
    std::vector<std::string> raw_args;
    raw_args.reserve(request.args.size());
    for (const AuthorArgument& argument : request.args) {
        std::size_t raw_length = 0;
        status = validate_argument_for_encoding(
            argument, limits.max_field_length, raw_length);
        if (!status) {
            return {{}, status};
        }
        raw_args.push_back(render_argument(argument));
    }
    Bytes body;
    body.reserve(
        9U + raw_args.size() + request.user.size() + request.port.size() +
        request.rem_addr.size());
    body.push_back(request.flags);
    body.push_back(request.authen_method);
    body.push_back(request.priv_lvl);
    body.push_back(request.authen_type);
    body.push_back(request.authen_service);
    body.push_back(static_cast<std::uint8_t>(request.user.size()));
    body.push_back(static_cast<std::uint8_t>(request.port.size()));
    body.push_back(static_cast<std::uint8_t>(request.rem_addr.size()));
    body.push_back(static_cast<std::uint8_t>(request.args.size()));
    for (const std::string& raw : raw_args) {
        body.push_back(static_cast<std::uint8_t>(raw.size()));
    }
    append_text(body, request.user);
    append_text(body, request.port);
    append_text(body, request.rem_addr);
    for (const std::string& raw : raw_args) {
        append_text(body, raw);
    }
    return {body, Status::ok()};
}

BytesResult encode_acct_reply(
    const AcctReply& reply,
    const ParseLimits& limits) {
    if (!is_known_acct_status(static_cast<std::uint8_t>(reply.status))) {
        return {{}, Status::fail(
                          ErrorCode::InvalidReplyStatus,
                          "unknown accounting REPLY status")};
    }
    if (reply.server_msg.size() > 0xFFFFU || reply.data.size() > 0xFFFFU) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "accounting REPLY field exceeds 16-bit length")};
    }
    if (reply.server_msg.size() > limits.max_field_length ||
        reply.data.size() > limits.max_field_length) {
        return {{}, Status::fail(
                          ErrorCode::FieldTooLong,
                          "accounting REPLY field exceeds policy limit")};
    }
    if (reply.args.size() > 0xFFU ||
        reply.args.size() > limits.max_arg_count) {
        return {{}, Status::fail(
                          ErrorCode::ArgCountTooLarge,
                          "accounting REPLY argument count exceeds policy limit")};
    }
    std::vector<std::string> raw_args;
    raw_args.reserve(reply.args.size());
    for (const AuthorArgument& argument : reply.args) {
        std::size_t raw_length = 0;
        Status status = validate_argument_for_encoding(
            argument, limits.max_field_length, raw_length);
        if (!status) {
            return {{}, status};
        }
        raw_args.push_back(render_argument(argument));
    }
    Bytes body;
    body.reserve(
        6U + raw_args.size() + reply.server_msg.size() + reply.data.size());
    append_be16(body, static_cast<std::uint16_t>(reply.server_msg.size()));
    append_be16(body, static_cast<std::uint16_t>(reply.data.size()));
    body.push_back(static_cast<std::uint8_t>(reply.status));
    body.push_back(static_cast<std::uint8_t>(reply.args.size()));
    for (const std::string& raw : raw_args) {
        body.push_back(static_cast<std::uint8_t>(raw.size()));
    }
    append_text(body, reply.server_msg);
    append_text(body, reply.data);
    for (const std::string& raw : raw_args) {
        append_text(body, raw);
    }
    return {body, Status::ok()};
}

Status PolicyStore::add(const PrincipalPolicy& policy) {
    if (policy.username.empty()) {
        return Status::fail(
            ErrorCode::InvalidArgument, "principal username must not be empty");
    }
    if (has_control_character(policy.username)) {
        return Status::fail(
            ErrorCode::ControlCharacter,
            "principal username contains a control character");
    }
    if (policy.max_priv_lvl > 15U) {
        return Status::fail(
            ErrorCode::InvalidPrivilege,
            "principal max privilege must be in 0..15");
    }
    if (policies_.find(policy.username) != policies_.end()) {
        return Status::fail(
            ErrorCode::InvalidArgument,
            "principal already exists");
    }
    policies_.emplace(policy.username, policy);
    return Status::ok();
}

const PrincipalPolicy* PolicyStore::find(std::string_view username) const {
    const auto policy = policies_.find(std::string(username));
    if (policy == policies_.end()) {
        return nullptr;
    }
    return &policy->second;
}

std::size_t PolicyStore::size() const noexcept {
    return policies_.size();
}

bool wildcard_match(std::string_view pattern, std::string_view value) {
    std::size_t pattern_index = 0;
    std::size_t value_index = 0;
    std::size_t star_index = std::string_view::npos;
    std::size_t star_value_index = 0;

    while (value_index < value.size()) {
        if (pattern_index < pattern.size() &&
            pattern[pattern_index] == '?') {
            ++pattern_index;
            ++value_index;
        } else if (
            pattern_index < pattern.size() &&
            pattern[pattern_index] == '*') {
            star_index = pattern_index++;
            star_value_index = value_index;
        } else if (
            pattern_index < pattern.size() &&
            ascii_lower(static_cast<std::uint8_t>(pattern[pattern_index])) ==
                ascii_lower(static_cast<std::uint8_t>(value[value_index]))) {
            ++pattern_index;
            ++value_index;
        } else if (star_index != std::string_view::npos) {
            pattern_index = star_index + 1U;
            value_index = ++star_value_index;
        } else {
            return false;
        }
    }
    while (pattern_index < pattern.size() &&
           pattern[pattern_index] == '*') {
        ++pattern_index;
    }
    return pattern_index == pattern.size();
}

AuthorizationArbiter::AuthorizationArbiter(const PolicyStore& policies)
    : policies_(policies) {}

AuthorizationResult AuthorizationArbiter::authorize(
    const AuthorRequest& request) const {
    auto deny = [](ErrorCode code, std::string detail) {
        AuthorizationResult result;
        result.allowed = false;
        result.status = Status::fail(code, std::move(detail));
        result.reason = result.status.detail;
        return result;
    };

    if (request.priv_lvl > 15U) {
        return deny(
            ErrorCode::InvalidPrivilege,
            "authorization priv_lvl must be in 0..15");
    }

    std::string identity = request.username;
    if (identity.empty()) {
        identity = request.user;
    }
    if (identity.empty()) {
        return deny(
            ErrorCode::UnknownUser,
            "authorization request does not identify a principal");
    }
    if (has_control_character(identity)) {
        return deny(
            ErrorCode::ControlCharacter,
            "authorization identity contains a control character");
    }
    const PrincipalPolicy* policy = policies_.find(identity);
    if (policy == nullptr) {
        return deny(ErrorCode::UnknownUser, "principal is not provisioned");
    }
    if (request.priv_lvl > policy->max_priv_lvl) {
        return deny(
            ErrorCode::PrivilegeExceeded,
            "requested privilege exceeds the principal's maximum");
    }

    std::size_t command_count = 0;
    std::string command;
    bool seen_privilege_argument = false;

    for (const AuthorArgument& argument : request.args) {
        if (argument.key.empty()) {
            return deny(
                ErrorCode::InvalidArgument,
                "authorization argument key must not be empty");
        }
        if (has_control_character(argument.key) ||
            has_control_character(argument.value)) {
            return deny(
                ErrorCode::ControlCharacter,
                "authorization argument contains a control character");
        }
        const std::string canonical_key = canonical_arg_key(argument.key);
        if (canonical_key == "cmd") {
            ++command_count;
            command = trim_ascii(argument.value);
            if (command_count > 1U) {
                return deny(
                    ErrorCode::DuplicateCommandKey,
                    "multiple 'cmd' authorization arguments are forbidden");
            }
            continue;
        }
        if (is_privilege_key(argument.key)) {
            if (seen_privilege_argument) {
                return deny(
                    ErrorCode::DuplicatePrivilegeKey,
                    "multiple privilege-level arguments are forbidden");
            }
            seen_privilege_argument = true;
            std::uint8_t argument_priv_lvl = 0;
            if (!parse_privilege_value(argument.value, argument_priv_lvl)) {
                return deny(
                    ErrorCode::InvalidPrivilege,
                    "authorization privilege argument must be in 0..15");
            }
            if (argument_priv_lvl > policy->max_priv_lvl) {
                return deny(
                    ErrorCode::PrivilegeExceeded,
                    "authorization privilege argument exceeds the principal's "
                    "maximum");
            }
            if (argument_priv_lvl != request.priv_lvl) {
                return deny(
                    ErrorCode::PrivilegeMismatch,
                    "authorization privilege argument conflicts with the "
                    "packet header");
            }
            continue;
        }
        if (is_command_arg_key(argument.key)) {
            for (const std::string& blocked :
                 policy->blocked_cmd_arg_patterns) {
                if (wildcard_match(blocked, argument.value) ||
                    wildcard_match(blocked, argument.raw)) {
                    return deny(
                        ErrorCode::BlockedCommandArgument,
                        "command argument matches a blocked high-risk "
                        "pattern");
                }
            }
        }
    }

    if (command_count == 0U) {
        if (policy->require_command) {
            return deny(
                ErrorCode::MissingCommand,
                "authorization request does not contain a command");
        }
    } else {
        if (command.empty()) {
            return deny(
                ErrorCode::MissingCommand,
                "authorization command value must not be empty");
        }
        bool command_allowed = false;
        for (const std::string& pattern : policy->allowed_commands) {
            if (wildcard_match(pattern, command)) {
                command_allowed = true;
                break;
            }
        }
        if (!command_allowed) {
            return deny(
                ErrorCode::UnauthorizedCommand,
                "command is not allowed by the principal's policy");
        }
    }

    AuthorizationResult result;
    result.allowed = true;
    result.status = Status::ok();
    return result;
}

TacacsServer::TacacsServer(
    HashFunction hash,
    PasswordVerifier password_verifier,
    PolicyStore policies,
    ServerOptions options)
    : hash_(std::move(hash)),
      password_verifier_(std::move(password_verifier)),
      policies_(std::move(policies)),
      authorizer_(policies_),
      options_(std::move(options)),
      sessions_tracker_(options_.max_remembered_sessions) {}

void TacacsServer::reset_sessions() noexcept {
    sessions_tracker_.clear();
    sessions_.clear();
}

Status TacacsServer::end_session(std::uint32_t session_id) {
    if (!sessions_tracker_.knows(session_id)) {
        return Status::fail(
            ErrorCode::SessionNotFound, "session_id is not tracked");
    }
    sessions_tracker_.finish(session_id);
    sessions_.erase(session_id);
    return Status::ok();
}

ProcessResult TacacsServer::fail(
    Status status,
    std::uint32_t session_id,
    bool close) {
    if (close) {
        sessions_tracker_.finish(session_id);
        sessions_.erase(session_id);
    }
    ProcessResult result;
    result.status = std::move(status);
    result.replied = false;
    result.accepted = false;
    return result;
}

ProcessResult TacacsServer::make_reply(
    const Header& request_header,
    MessageType type,
    const Bytes& plaintext_body,
    const Bytes& shared_secret) {
    const std::uint16_t next_seq =
        static_cast<std::uint16_t>(request_header.seq_no) + 1U;
    if (next_seq > 0xFEU) {
        return fail(
            Status::fail(
                ErrorCode::SequenceWrap,
                "server reply sequence would leave the 8-bit sequence space"),
            request_header.session_id,
            true);
    }

    Header reply_header;
    reply_header.major_version = request_header.major_version;
    reply_header.minor_version = request_header.minor_version;
    reply_header.type = type;
    reply_header.seq_no = static_cast<std::uint8_t>(next_seq);
    reply_header.flags = static_cast<std::uint8_t>(
        request_header.flags & kSingleConnectFlag);
    if ((request_header.flags & kUnencryptedFlag) != 0U) {
        reply_header.flags = static_cast<std::uint8_t>(
            reply_header.flags | kUnencryptedFlag);
    }
    reply_header.session_id = request_header.session_id;
    reply_header.length = static_cast<std::uint32_t>(plaintext_body.size());

    Bytes wire_body;
    if ((reply_header.flags & kUnencryptedFlag) == 0U) {
        BytesResult encrypted = tacacs_crypt(
            reply_header, shared_secret, hash_, plaintext_body);
        if (!encrypted) {
            return fail(
                encrypted.status, request_header.session_id, true);
        }
        wire_body = std::move(encrypted.value);
    } else {
        wire_body = plaintext_body;
    }

    BytesResult header_bytes = encode_header(reply_header);
    if (!header_bytes) {
        return fail(header_bytes.status, request_header.session_id, true);
    }

    ProcessResult result;
    result.replied = true;
    result.reply_packet = std::move(header_bytes.value);
    result.reply_packet.insert(
        result.reply_packet.end(), wire_body.begin(), wire_body.end());
    return result;
}

ProcessResult TacacsServer::handle_authen(
    const Header& header,
    ServerSession& session,
    const Bytes& plaintext_body,
    const Bytes& shared_secret) {
    const bool is_continue =
        session.auth_stage == AuthStage::AwaitingUser ||
        session.auth_stage == AuthStage::AwaitingPassword;

    if (is_continue) {
        auto parsed = parse_authen_continue(plaintext_body, options_.parse);
        if (!parsed) {
            return fail(parsed.status, header.session_id, true);
        }
        AuthenContinue cont = std::move(parsed.value);
        if ((cont.flags & kAuthenContinueAbortFlag) != 0U) {
            sessions_tracker_.finish(header.session_id);
            sessions_.erase(header.session_id);
            return ProcessResult{};
        }

        if (session.auth_stage == AuthStage::AwaitingUser) {
            const std::string username = trim_ascii(cont.user_msg);
            if (username.empty()) {
                return fail(
                    Status::fail(
                        ErrorCode::AuthenticationFlowViolation,
                        "CONTINUE did not provide the requested username"),
                    header.session_id,
                    true);
            }
            const PrincipalPolicy* policy = policies_.find(username);
            if (policy == nullptr) {
                AuthenReply reply;
                reply.status = AuthenStatus::Fail;
                reply.server_msg = "unknown principal";
                session.authenticated = false;
                session.auth_stage = AuthStage::Complete;
                BytesResult encoded =
                    encode_authen_reply(reply, options_.parse);
                if (!encoded) {
                    return fail(encoded.status, header.session_id, true);
                }
                return make_reply(
                    header,
                    MessageType::Authen,
                    encoded.value,
                    shared_secret);
            }
            if (session.start.priv_lvl > policy->max_priv_lvl) {
                AuthenReply reply;
                reply.status = AuthenStatus::Fail;
                reply.server_msg = "requested privilege is not permitted";
                session.authenticated = false;
                session.auth_stage = AuthStage::Complete;
                BytesResult encoded =
                    encode_authen_reply(reply, options_.parse);
                if (!encoded) {
                    return fail(encoded.status, header.session_id, true);
                }
                return make_reply(
                    header,
                    MessageType::Authen,
                    encoded.value,
                    shared_secret);
            }
            session.start.user = username;
            session.auth_stage = AuthStage::AwaitingPassword;
            AuthenReply reply;
            reply.status = AuthenStatus::GetPass;
            reply.flags = kAuthenReplyNoEchoFlag;
            reply.server_msg = "Password:";
            BytesResult encoded =
                encode_authen_reply(reply, options_.parse);
            if (!encoded) {
                return fail(encoded.status, header.session_id, true);
            }
            return make_reply(
                header,
                MessageType::Authen,
                encoded.value,
                shared_secret);
        }

        if (session.auth_stage != AuthStage::AwaitingPassword) {
            return fail(
                Status::fail(
                    ErrorCode::AuthenticationFlowViolation,
                    "CONTINUE did not match the authentication state"),
                header.session_id,
                true);
        }

        std::string credential = cont.user_msg;
        if (credential.empty()) {
            credential = cont.data;
        }
        bool verified = false;
        if (password_verifier_) {
            verified =
                password_verifier_(session.start.user, credential, session.start);
        }
        AuthenReply reply;
        if (verified) {
            const PrincipalPolicy* policy =
                policies_.find(session.start.user);
            if (policy == nullptr) {
                reply.status = AuthenStatus::Fail;
                reply.server_msg = "unknown principal";
                session.authenticated = false;
            } else {
                reply.status = AuthenStatus::Pass;
                session.authenticated = true;
                session.granted_priv_lvl = policy->max_priv_lvl;
            }
        } else {
            reply.status = AuthenStatus::Fail;
            reply.server_msg = "authentication failed";
            session.authenticated = false;
        }
        session.auth_stage = AuthStage::Complete;
        BytesResult encoded = encode_authen_reply(reply, options_.parse);
        if (!encoded) {
            return fail(encoded.status, header.session_id, true);
        }
        ProcessResult result = make_reply(
            header,
            MessageType::Authen,
            encoded.value,
            shared_secret);
        if (!result) {
            return result;
        }
        result.accepted = session.authenticated;
        return result;
    }

    auto parsed = parse_authen_start(plaintext_body, options_.parse);
    if (!parsed) {
        return fail(parsed.status, header.session_id, true);
    }
    AuthenStart start = std::move(parsed.value);
    if (start.action !=
        static_cast<std::uint8_t>(AuthenAction::Login)) {
        return fail(
            Status::fail(
                ErrorCode::UnsupportedAuthentication,
                "only LOGIN authentication actions are supported"),
            header.session_id,
            true);
    }
    if (start.authen_type !=
            static_cast<std::uint8_t>(AuthenType::Ascii) &&
        start.authen_type !=
            static_cast<std::uint8_t>(AuthenType::Pap)) {
        return fail(
            Status::fail(
                ErrorCode::UnsupportedAuthentication,
                "only ASCII and PAP login authentication are supported"),
            header.session_id,
            true);
    }

    session.start = start;
    session.authenticated = false;
    session.granted_priv_lvl = 0U;
    if (start.user.empty()) {
        session.auth_stage = AuthStage::AwaitingUser;
        AuthenReply reply;
        reply.status = AuthenStatus::GetUser;
        reply.server_msg = "Username:";
        BytesResult encoded = encode_authen_reply(reply, options_.parse);
        if (!encoded) {
            return fail(encoded.status, header.session_id, true);
        }
        return make_reply(
            header,
            MessageType::Authen,
            encoded.value,
            shared_secret);
    }

    const PrincipalPolicy* policy = policies_.find(start.user);
    if (policy == nullptr) {
        AuthenReply reply;
        reply.status = AuthenStatus::Fail;
        reply.server_msg = "unknown principal";
        session.auth_stage = AuthStage::Complete;
        BytesResult encoded = encode_authen_reply(reply, options_.parse);
        if (!encoded) {
            return fail(encoded.status, header.session_id, true);
        }
        return make_reply(
            header,
            MessageType::Authen,
            encoded.value,
            shared_secret);
    }
    if (start.priv_lvl > policy->max_priv_lvl) {
        AuthenReply reply;
        reply.status = AuthenStatus::Fail;
        reply.server_msg = "requested privilege is not permitted";
        session.auth_stage = AuthStage::Complete;
        BytesResult encoded = encode_authen_reply(reply, options_.parse);
        if (!encoded) {
            return fail(encoded.status, header.session_id, true);
        }
        return make_reply(
            header,
            MessageType::Authen,
            encoded.value,
            shared_secret);
    }

    if (!start.data.empty()) {
        bool verified = false;
        if (password_verifier_) {
            verified =
                password_verifier_(start.user, start.data, start);
        }
        AuthenReply reply;
        reply.status =
            verified ? AuthenStatus::Pass : AuthenStatus::Fail;
        reply.server_msg =
            verified ? std::string() : std::string("authentication failed");
        session.authenticated = verified;
        session.auth_stage = AuthStage::Complete;
        if (verified) {
            session.granted_priv_lvl = policy->max_priv_lvl;
        }
        BytesResult encoded = encode_authen_reply(reply, options_.parse);
        if (!encoded) {
            return fail(encoded.status, header.session_id, true);
        }
        ProcessResult result = make_reply(
            header,
            MessageType::Authen,
            encoded.value,
            shared_secret);
        if (!result) {
            return result;
        }
        result.accepted = session.authenticated;
        return result;
    }

    session.auth_stage = AuthStage::AwaitingPassword;
    AuthenReply reply;
    reply.status = AuthenStatus::GetPass;
    reply.flags = kAuthenReplyNoEchoFlag;
    reply.server_msg = "Password:";
    BytesResult encoded = encode_authen_reply(reply, options_.parse);
    if (!encoded) {
        return fail(encoded.status, header.session_id, true);
    }
    return make_reply(
        header,
        MessageType::Authen,
        encoded.value,
        shared_secret);
}

ProcessResult TacacsServer::handle_author(
    const Header& header,
    ServerSession& session,
    const Bytes& plaintext_body,
    const Bytes& shared_secret) {
    auto parsed = parse_author_request(plaintext_body, options_.parse);
    if (!parsed) {
        return fail(parsed.status, header.session_id, true);
    }
    AuthorRequest request = std::move(parsed.value);
    std::string identity = request.username;
    if (identity.empty()) {
        identity = request.user;
    }

    if (options_.require_authenticated_authorization &&
        !session.authenticated) {
        return fail(
            Status::fail(
                ErrorCode::NotAuthenticated,
                "authorization requires an authenticated TACACS+ session"),
            header.session_id,
            true);
    }
    if (session.authenticated && identity.empty()) {
        identity = session.start.user;
        request.username = identity;
    }
    if (session.authenticated && identity != session.start.user) {
        return fail(
            Status::fail(
                ErrorCode::NotAuthenticated,
                "authorization identity does not match the authenticated "
                "principal"),
            header.session_id,
            true);
    }

    const PrincipalPolicy* policy = policies_.find(identity);
    if (policy == nullptr) {
        AuthorReply reply;
        reply.status = AuthorStatus::Fail;
        reply.server_msg = "unknown principal";
        BytesResult encoded = encode_author_reply(reply, options_.parse);
        if (!encoded) {
            return fail(encoded.status, header.session_id, true);
        }
        return make_reply(
            header,
            MessageType::Author,
            encoded.value,
            shared_secret);
    }
    if (request.priv_lvl > policy->max_priv_lvl) {
        AuthorReply reply;
        reply.status = AuthorStatus::Fail;
        reply.server_msg = "requested privilege is not permitted";
        BytesResult encoded = encode_author_reply(reply, options_.parse);
        if (!encoded) {
            return fail(encoded.status, header.session_id, true);
        }
        return make_reply(
            header,
            MessageType::Author,
            encoded.value,
            shared_secret);
    }

    const AuthorizationResult decision = authorizer_.authorize(request);
    AuthorReply reply;
    reply.status =
        decision.allowed ? AuthorStatus::PassAdd : AuthorStatus::Fail;
    if (!decision.allowed) {
        reply.server_msg = decision.reason;
    }
    BytesResult encoded = encode_author_reply(reply, options_.parse);
    if (!encoded) {
        return fail(encoded.status, header.session_id, true);
    }
    ProcessResult result = make_reply(
        header,
        MessageType::Author,
        encoded.value,
        shared_secret);
    if (!result) {
        return result;
    }
    result.accepted = decision.allowed;
    return result;
}

ProcessResult TacacsServer::handle_acct(
    const Header& header,
    const Bytes& plaintext_body,
    const Bytes& shared_secret) {
    auto parsed = parse_acct_request(plaintext_body, options_.parse);
    if (!parsed) {
        return fail(parsed.status, header.session_id, true);
    }
    AcctReply reply;
    reply.status = AcctStatus::Success;
    BytesResult encoded = encode_acct_reply(reply, options_.parse);
    if (!encoded) {
        return fail(encoded.status, header.session_id, true);
    }
    return make_reply(
        header,
        MessageType::Acct,
        encoded.value,
        shared_secret);
}

ProcessResult TacacsServer::process(
    const Bytes& packet,
    const Bytes& shared_secret) {
    auto parsed_header =
        parse_header(packet, options_.header, HeaderRole::ClientRequest);
    if (!parsed_header) {
        ProcessResult result;
        result.status = parsed_header.status;
        return result;
    }
    const Header header = parsed_header.value;
    if (shared_secret.empty()) {
        ProcessResult result;
        result.status = Status::fail(
            ErrorCode::EmptySecret,
            "TACACS+ shared secret must not be empty");
        return result;
    }

    SessionAdmitResult admission =
        sessions_tracker_.admit(header.session_id, header.seq_no);
    if (!admission) {
        ProcessResult result;
        result.status = admission.status;
        return result;
    }

    if (admission.admission == SessionAdmission::NewSession) {
        if (sessions_.size() >= options_.max_active_sessions) {
            sessions_tracker_.finish(header.session_id);
            return fail(
                Status::fail(
                    ErrorCode::SessionCapacity,
                    "active server session limit reached"),
                header.session_id,
                false);
        }
        ServerSession session;
        session.secret = shared_secret;
        sessions_.emplace(header.session_id, std::move(session));
    } else {
        auto existing = sessions_.find(header.session_id);
        if (existing == sessions_.end()) {
            sessions_tracker_.finish(header.session_id);
            return fail(
                Status::fail(
                    ErrorCode::SessionNotFound,
                    "server session state is unavailable"),
                header.session_id,
                false);
        }
        if (existing->second.secret != shared_secret) {
            return fail(
                Status::fail(
                    ErrorCode::SecretMismatch,
                    "shared secret changed within a TACACS+ session"),
                header.session_id,
                true);
        }
    }

    auto session = sessions_.find(header.session_id);
    if (session == sessions_.end()) {
        sessions_tracker_.finish(header.session_id);
        return fail(
            Status::fail(
                ErrorCode::SessionNotFound,
                "server session state is unavailable"),
            header.session_id,
            false);
    }

    Bytes plaintext_body(
        packet.begin() + static_cast<std::ptrdiff_t>(kHeaderSize),
        packet.end());
    if ((header.flags & kUnencryptedFlag) == 0U) {
        BytesResult decrypted =
            tacacs_crypt(header, shared_secret, hash_, plaintext_body);
        if (!decrypted) {
            return fail(decrypted.status, header.session_id, true);
        }
        plaintext_body = std::move(decrypted.value);
    }

    switch (header.type) {
        case MessageType::Authen:
            return handle_authen(
                header,
                session->second,
                plaintext_body,
                shared_secret);
        case MessageType::Author:
            return handle_author(
                header,
                session->second,
                plaintext_body,
                shared_secret);
        case MessageType::Acct:
            return handle_acct(header, plaintext_body, shared_secret);
    }
    return fail(
        Status::fail(
            ErrorCode::UnsupportedMessage,
            "unsupported TACACS+ message type"),
        header.session_id,
        true);
}

}  // namespace tacacs
