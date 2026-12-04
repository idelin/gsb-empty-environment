#include "mschapv2/mschapv2.h"

#include <cstring>
#include <mutex>
#include <unordered_set>

namespace mschapv2 {
namespace {

template <typename T>
Result<T> fail(ErrorCode code, std::string detail = {}) {
    if (detail.empty()) {
        detail = std::string(error_message(code));
    }
    return Result<T>(code, std::move(detail));
}

std::uint16_t read_be16(const std::uint8_t* data) noexcept {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8U) |
        static_cast<std::uint16_t>(data[1]));
}

struct PacketHeader {
    std::uint8_t identifier = 0;
    std::uint16_t length = 0;
};

template <typename T>
Result<PacketHeader> parse_header(ByteView packet, MessageCode expected) {
    if (packet.data == nullptr || packet.size < 4) {
        return fail<PacketHeader>(ErrorCode::TruncatedPacket);
    }

    const MessageCode code = static_cast<MessageCode>(packet.data[0]);
    if (code != expected) {
        return fail<PacketHeader>(ErrorCode::UnexpectedCode,
                                  "unexpected CHAP message code");
    }

    const std::uint16_t declared_length = read_be16(packet.data + 2);
    if (declared_length != packet.size) {
        return fail<PacketHeader>(ErrorCode::LengthMismatch,
                                  "CHAP Length does not equal packet size");
    }

    PacketHeader header;
    header.identifier = packet.data[1];
    header.length = declared_length;
    return header;
}

Result<std::string> parse_name(ByteView packet, std::size_t offset,
                               bool required) {
    if (offset > packet.size) {
        return fail<std::string>(ErrorCode::TruncatedPacket);
    }

    std::size_t end = packet.size;
    for (std::size_t i = offset; i < packet.size; ++i) {
        if (packet.data[i] == 0) {
            end = i;
            for (std::size_t j = i + 1; j < packet.size; ++j) {
                if (packet.data[j] != 0) {
                    return fail<std::string>(
                        ErrorCode::InvalidName,
                        "non-zero data follows the Name terminator");
                }
            }
            break;
        }
    }

    if (end == offset && required) {
        return fail<std::string>(ErrorCode::EmptyName);
    }

    return std::string(reinterpret_cast<const char*>(packet.data + offset),
                       end - offset);
}

bool all_zero(const std::uint8_t* data, std::size_t size) noexcept {
    for (std::size_t i = 0; i < size; ++i) {
        if (data[i] != 0) {
            return false;
        }
    }
    return true;
}

bool is_space(std::uint8_t value) noexcept {
    return value == ' ' || value == '\t';
}

bool is_upper_key(std::uint8_t value) noexcept {
    return value >= 'A' && value <= 'Z';
}

bool is_known_key(std::uint8_t value) noexcept {
    return value == 'S' || value == 'M' || value == 'E' || value == 'R' ||
           value == 'C' || value == 'V';
}

bool is_hex_digit(std::uint8_t value) noexcept {
    return (value >= '0' && value <= '9') ||
           (value >= 'A' && value <= 'F') ||
           (value >= 'a' && value <= 'f');
}

std::uint8_t hex_value(std::uint8_t value) noexcept {
    if (value >= '0' && value <= '9') {
        return static_cast<std::uint8_t>(value - '0');
    }
    if (value >= 'A' && value <= 'F') {
        return static_cast<std::uint8_t>(value - 'A' + 10);
    }
    return static_cast<std::uint8_t>(value - 'a' + 10);
}

std::string upper_hex(const std::uint8_t* data, std::size_t size) {
    std::string result;
    result.reserve(size * 2);
    for (std::size_t i = 0; i < size; ++i) {
        const std::uint8_t value = data[i];
        const std::uint8_t high = static_cast<std::uint8_t>(value >> 4U);
        const std::uint8_t low = static_cast<std::uint8_t>(value & 0x0FU);
        result.push_back(static_cast<char>(high < 10 ? '0' + high
                                                     : 'A' + high - 10));
        result.push_back(static_cast<char>(low < 10 ? '0' + low
                                                    : 'A' + low - 10));
    }
    return result;
}

bool decode_hex_20(const std::string& text, ByteArray20& output) noexcept {
    if (text.size() != output.size() * 2) {
        return false;
    }
    for (std::size_t i = 0; i < output.size(); ++i) {
        const std::uint8_t high = static_cast<std::uint8_t>(text[i * 2]);
        const std::uint8_t low = static_cast<std::uint8_t>(text[i * 2 + 1]);
        if (!is_hex_digit(high) || !is_hex_digit(low)) {
            return false;
        }
        output[i] = static_cast<std::uint8_t>((hex_value(high) << 4U) |
                                              hex_value(low));
    }
    return true;
}

Result<MessageFields> parse_fields(ByteView payload) {
    MessageFields fields;
    std::size_t pos = 0;

    while (pos < payload.size) {
        while (pos < payload.size && is_space(payload.data[pos])) {
            ++pos;
        }
        if (pos == payload.size) {
            break;
        }

        if (pos + 2 > payload.size || !is_upper_key(payload.data[pos]) ||
            payload.data[pos + 1] != '=') {
            return fail<MessageFields>(
                ErrorCode::MalformedFields,
                "expected an uppercase single-letter key followed by '='");
        }

        const std::uint8_t key = payload.data[pos];
        if (!is_known_key(key)) {
            return fail<MessageFields>(ErrorCode::UnknownField);
        }

        pos += 2;
        const std::size_t value_begin = pos;
        std::size_t value_end = payload.size;

        if (key == 'M') {
            std::size_t scan = pos;
            while (scan < payload.size) {
                while (scan < payload.size && !is_space(payload.data[scan])) {
                    ++scan;
                }
                const std::size_t separator = scan;
                while (scan < payload.size && is_space(payload.data[scan])) {
                    ++scan;
                }
                if (separator != scan && scan + 1 < payload.size &&
                    is_upper_key(payload.data[scan]) &&
                    payload.data[scan + 1] == '=' &&
                    is_known_key(payload.data[scan])) {
                    value_end = separator;
                    break;
                }
            }
        } else {
            while (pos < payload.size && !is_space(payload.data[pos])) {
                ++pos;
            }
            value_end = pos;
        }

        if (value_end <= value_begin) {
            return fail<MessageFields>(ErrorCode::MalformedFields,
                                       "empty key-value field");
        }

        std::string value(
            reinterpret_cast<const char*>(payload.data + value_begin),
            value_end - value_begin);
        for (char ch : value) {
            if (static_cast<unsigned char>(ch) < 0x20 ||
                static_cast<unsigned char>(ch) == 0x7F) {
                return fail<MessageFields>(ErrorCode::MalformedFields,
                                           "control character in field");
            }
        }

        std::optional<std::string>* destination = nullptr;
        switch (key) {
            case 'S':
                destination = &fields.s;
                break;
            case 'M':
                destination = &fields.m;
                break;
            case 'E':
                destination = &fields.e;
                break;
            case 'R':
                destination = &fields.r;
                break;
            case 'C':
                destination = &fields.c;
                break;
            case 'V':
                destination = &fields.v;
                break;
            default:
                break;
        }

        if (*destination) {
            return fail<MessageFields>(ErrorCode::DuplicateField);
        }
        *destination = std::move(value);
        pos = value_end;
    }

    if (!fields.s && !fields.m && !fields.e && !fields.r && !fields.c &&
        !fields.v) {
        return fail<MessageFields>(ErrorCode::MissingRequiredField,
                                   "message contains no fields");
    }

    if (fields.v && *fields.v != "3") {
        return fail<MessageFields>(
            ErrorCode::UnsupportedVersion,
            "MS-CHAPv2 requires V=3; version downgrade rejected");
    }

    return fields;
}

std::uint8_t odd_parity_byte(std::uint8_t value) noexcept {
    std::uint8_t bits = value;
    bits ^= static_cast<std::uint8_t>(bits >> 4U);
    bits ^= static_cast<std::uint8_t>(bits >> 2U);
    bits ^= static_cast<std::uint8_t>(bits >> 1U);
    return static_cast<std::uint8_t>(value | ((bits & 1U) ? 0U : 1U));
}

void expand_des_key(const std::uint8_t* seven, std::uint8_t* eight) noexcept {
    eight[0] = static_cast<std::uint8_t>(seven[0] & 0xFEU);
    eight[1] = static_cast<std::uint8_t>(
        ((seven[0] << 7U) | (seven[1] >> 1U)) & 0xFEU);
    eight[2] = static_cast<std::uint8_t>(
        ((seven[1] << 6U) | (seven[2] >> 2U)) & 0xFEU);
    eight[3] = static_cast<std::uint8_t>(
        ((seven[2] << 5U) | (seven[3] >> 3U)) & 0xFEU);
    eight[4] = static_cast<std::uint8_t>(
        ((seven[3] << 4U) | (seven[4] >> 4U)) & 0xFEU);
    eight[5] = static_cast<std::uint8_t>(
        ((seven[4] << 3U) | (seven[5] >> 5U)) & 0xFEU);
    eight[6] = static_cast<std::uint8_t>(
        ((seven[5] << 2U) | (seven[6] >> 6U)) & 0xFEU);
    eight[7] = static_cast<std::uint8_t>((seven[6] << 1U) & 0xFEU);

    for (std::size_t i = 0; i < 8; ++i) {
        eight[i] = odd_parity_byte(eight[i]);
    }
}

bool digest_sha1(const CryptoBackend& crypto, const std::uint8_t* input,
                 std::size_t size, ByteArray20& output) {
    return crypto.sha1(input, size, output.data());
}

bool digest_md4(const CryptoBackend& crypto, const std::uint8_t* input,
                std::size_t size, ByteArray16& output) {
    return crypto.md4(input, size, output.data());
}

Bytes concat(std::initializer_list<ByteView> parts) {
    std::size_t total = 0;
    for (const ByteView part : parts) {
        total += part.size;
    }

    Bytes result;
    result.reserve(total);
    for (const ByteView part : parts) {
        if (part.size != 0) {
            result.insert(result.end(), part.data, part.data + part.size);
        }
    }
    return result;
}

constexpr char kAuthenticatorMagic1[] =
    "Magic server to client signing constant";
constexpr char kAuthenticatorMagic2[] =
    "Pad to make it do more than one iteration";
constexpr char kMasterKeyMagic[] = "This is the MPPE Master Key";
constexpr char kClientSendMagic[] =
    "On the client side, this is the send key; on the server side, it is the "
    "receive key.";
constexpr char kServerSendMagic[] =
    "On the client side, this is the receive key; on the server side, it is "
    "the send key.";

static_assert(sizeof(kAuthenticatorMagic1) - 1 == 39,
              "RFC 2759 magic 1 length");
static_assert(sizeof(kAuthenticatorMagic2) - 1 == 41,
              "RFC 2759 magic 2 length");
static_assert(sizeof(kMasterKeyMagic) - 1 == 27,
              "RFC 3079 master key magic length");
static_assert(sizeof(kClientSendMagic) - 1 == 84,
              "RFC 3079 client send magic length");
static_assert(sizeof(kServerSendMagic) - 1 == 84,
              "RFC 3079 server send magic length");

std::string user_name_without_domain(const std::string& name) {
    const std::size_t separator = name.rfind('\\');
    if (separator == std::string::npos) {
        return name;
    }
    return name.substr(separator + 1);
}

struct Key16Hash {
    std::size_t operator()(const ByteArray16& key) const noexcept {
        std::size_t result = 1469598103934665603ULL;
        for (std::uint8_t byte : key) {
            result ^= static_cast<std::size_t>(byte);
            result *= 1099511628211ULL;
        }
        return result;
    }
};

struct Key16Equal {
    bool operator()(const ByteArray16& left,
                    const ByteArray16& right) const noexcept {
        return constant_time_equal(left.data(), right.data(), left.size());
    }
};

}  // namespace

std::string_view error_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None:
            return "none";
        case ErrorCode::CryptoBackendMissing:
            return "crypto_backend_missing";
        case ErrorCode::CryptoFailure:
            return "crypto_failure";
        case ErrorCode::TruncatedPacket:
            return "truncated_packet";
        case ErrorCode::LengthMismatch:
            return "length_mismatch";
        case ErrorCode::UnexpectedCode:
            return "unexpected_code";
        case ErrorCode::InvalidValueSize:
            return "invalid_value_size";
        case ErrorCode::LegacyFallback:
            return "legacy_fallback";
        case ErrorCode::EmptyName:
            return "empty_name";
        case ErrorCode::InvalidName:
            return "invalid_name";
        case ErrorCode::ReservedBitsNonZero:
            return "reserved_bits_nonzero";
        case ErrorCode::InvalidFlags:
            return "invalid_flags";
        case ErrorCode::MalformedFields:
            return "malformed_fields";
        case ErrorCode::DuplicateField:
            return "duplicate_field";
        case ErrorCode::UnknownField:
            return "unknown_field";
        case ErrorCode::MissingRequiredField:
            return "missing_required_field";
        case ErrorCode::UnsupportedVersion:
            return "unsupported_version";
        case ErrorCode::InvalidAuthenticatorResponse:
            return "invalid_authenticator_response";
        case ErrorCode::InvalidPassword:
            return "invalid_password";
        case ErrorCode::PasswordTooLong:
            return "password_too_long";
        case ErrorCode::AuthenticationFailed:
            return "authentication_failed";
        case ErrorCode::AuthenticatorResponseMismatch:
            return "authenticator_response_mismatch";
        case ErrorCode::IdentifierMismatch:
            return "identifier_mismatch";
        case ErrorCode::InvalidState:
            return "invalid_state";
        case ErrorCode::ReplayDetected:
            return "replay_detected";
        case ErrorCode::ReflectionDetected:
            return "reflection_detected";
        case ErrorCode::ReplayCapacityExceeded:
            return "replay_capacity_exceeded";
    }
    return "unknown";
}

std::string_view error_message(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::None:
            return "no error";
        case ErrorCode::CryptoBackendMissing:
            return "MD4, SHA-1 and DES callbacks must all be provided";
        case ErrorCode::CryptoFailure:
            return "a host crypto callback reported failure";
        case ErrorCode::TruncatedPacket:
            return "packet is shorter than its required header or value";
        case ErrorCode::LengthMismatch:
            return "packet Length field does not equal the supplied size";
        case ErrorCode::UnexpectedCode:
            return "CHAP message Code does not match the requested phase";
        case ErrorCode::InvalidValueSize:
            return "CHAP Value-Size is not valid for MS-CHAPv2";
        case ErrorCode::LegacyFallback:
            return "legacy MS-CHAPv1 or LM fallback is forbidden";
        case ErrorCode::EmptyName:
            return "Name must not be empty";
        case ErrorCode::InvalidName:
            return "Name contains data after a NUL terminator";
        case ErrorCode::ReservedBitsNonZero:
            return "the MS-CHAPv2 Reserved field must be zero";
        case ErrorCode::InvalidFlags:
            return "the MS-CHAPv2 Flags field must be zero";
        case ErrorCode::MalformedFields:
            return "Success/Failure fields are malformed";
        case ErrorCode::DuplicateField:
            return "Success/Failure fields contain a duplicate key";
        case ErrorCode::UnknownField:
            return "Success/Failure fields contain an unsupported key";
        case ErrorCode::MissingRequiredField:
            return "a required Success/Failure field is missing";
        case ErrorCode::UnsupportedVersion:
            return "V must be exactly 3; version downgrade rejected";
        case ErrorCode::InvalidAuthenticatorResponse:
            return "S must contain exactly 40 hexadecimal characters";
        case ErrorCode::InvalidPassword:
            return "password is not valid UTF-8";
        case ErrorCode::PasswordTooLong:
            return "password exceeds the RFC 2759 256-character limit";
        case ErrorCode::AuthenticationFailed:
            return "NT-Response does not match the supplied credentials";
        case ErrorCode::AuthenticatorResponseMismatch:
            return "Success does not prove the peer password";
        case ErrorCode::IdentifierMismatch:
            return "CHAP Identifier differs between phases";
        case ErrorCode::InvalidState:
            return "message is not valid in the current handshake state";
        case ErrorCode::ReplayDetected:
            return "challenge was already observed";
        case ErrorCode::ReflectionDetected:
            return "AuthenticatorChallenge equals PeerChallenge";
        case ErrorCode::ReplayCapacityExceeded:
            return "challenge replay cache is full";
    }
    return "unknown error";
}

Result<ChallengePacket> parse_challenge(ByteView packet) {
    auto header = parse_header<ChallengePacket>(packet, MessageCode::Challenge);
    if (!header) {
        return Result<ChallengePacket>(header.error(), header.message());
    }
    if (packet.size < 6) {
        return fail<ChallengePacket>(ErrorCode::TruncatedPacket);
    }

    const std::uint16_t value_size = read_be16(packet.data + 4);
    if (value_size != kChallengeLength) {
        if (value_size == 8) {
            return fail<ChallengePacket>(
                ErrorCode::LegacyFallback,
                "MS-CHAPv1 uses an 8-byte AuthenticatorChallenge");
        }
        return fail<ChallengePacket>(ErrorCode::InvalidValueSize);
    }
    if (packet.size < 6 + kChallengeLength) {
        return fail<ChallengePacket>(ErrorCode::TruncatedPacket);
    }

    auto name = parse_name(packet, 6 + kChallengeLength, true);
    if (!name) {
        return Result<ChallengePacket>(name.error(), name.message());
    }

    ChallengePacket challenge;
    challenge.identifier = header->identifier;
    challenge.length = header->length;
    challenge.value_size = value_size;
    std::memcpy(challenge.authenticator_challenge.data(), packet.data + 6,
                kChallengeLength);
    challenge.name = std::move(*name);
    return challenge;
}

Result<ResponsePacket> parse_response(ByteView packet) {
    auto header = parse_header<ResponsePacket>(packet, MessageCode::Response);
    if (!header) {
        return Result<ResponsePacket>(header.error(), header.message());
    }
    if (packet.size < 6) {
        return fail<ResponsePacket>(ErrorCode::TruncatedPacket);
    }

    const std::uint16_t value_size = read_be16(packet.data + 4);
    if (value_size != 49) {
        if (value_size == 24 || value_size == 48 || value_size == 50) {
            return fail<ResponsePacket>(
                ErrorCode::LegacyFallback,
                "MS-CHAPv1 or LM response layout is forbidden");
        }
        return fail<ResponsePacket>(ErrorCode::InvalidValueSize);
    }
    if (packet.size < 6 + 49) {
        return fail<ResponsePacket>(ErrorCode::TruncatedPacket);
    }

    const std::uint8_t* peer = packet.data + 6;
    const std::uint8_t* reserved = packet.data + 22;
    const std::uint8_t* nt_response = packet.data + 30;
    const std::uint8_t flags = packet.data[54];

    if (!all_zero(reserved, 8)) {
        return fail<ResponsePacket>(
            ErrorCode::ReservedBitsNonZero,
            "Reserved bytes may contain a legacy LM response");
    }
    if (flags != 0) {
        return fail<ResponsePacket>(
            ErrorCode::InvalidFlags,
            "MS-CHAPv1 compatibility flags are not accepted");
    }
    if (all_zero(nt_response, 24)) {
        return fail<ResponsePacket>(
            ErrorCode::LegacyFallback,
            "zero NT-Response is an LM-only downgrade attempt");
    }

    auto name = parse_name(packet, 6 + 49, false);
    if (!name) {
        return Result<ResponsePacket>(name.error(), name.message());
    }

    ResponsePacket response;
    response.identifier = header->identifier;
    response.length = header->length;
    response.value_size = value_size;
    std::memcpy(response.peer_challenge.data(), peer, kChallengeLength);
    std::memcpy(response.reserved.data(), reserved, response.reserved.size());
    std::memcpy(response.nt_response.data(), nt_response, kNtResponseLength);
    response.flags = flags;
    response.name = std::move(*name);
    return response;
}

Result<SuccessPacket> parse_success(ByteView packet) {
    auto header = parse_header<SuccessPacket>(packet, MessageCode::Success);
    if (!header) {
        return Result<SuccessPacket>(header.error(), header.message());
    }

    ByteView payload{packet.data + 4, packet.size - 4};
    auto fields = parse_fields(payload);
    if (!fields) {
        return Result<SuccessPacket>(fields.error(), fields.message());
    }
    if (!fields->s) {
        return fail<SuccessPacket>(ErrorCode::MissingRequiredField,
                                   "Success requires S=");
    }

    SuccessPacket success;
    success.identifier = header->identifier;
    success.length = header->length;
    if (!decode_hex_20(*fields->s, success.authenticator_response)) {
        return fail<SuccessPacket>(ErrorCode::InvalidAuthenticatorResponse);
    }
    fields->s = upper_hex(success.authenticator_response.data(),
                          success.authenticator_response.size());
    success.authenticator_response_text = "S=" + *fields->s;
    success.fields = std::move(*fields);
    return success;
}

Result<FailurePacket> parse_failure(ByteView packet) {
    auto header = parse_header<FailurePacket>(packet, MessageCode::Failure);
    if (!header) {
        return Result<FailurePacket>(header.error(), header.message());
    }

    ByteView payload{packet.data + 4, packet.size - 4};
    auto fields = parse_fields(payload);
    if (!fields) {
        return Result<FailurePacket>(fields.error(), fields.message());
    }
    if (!fields->e) {
        return fail<FailurePacket>(ErrorCode::MissingRequiredField,
                                   "Failure requires E=");
    }
    if (!fields->v) {
        return fail<FailurePacket>(ErrorCode::MissingRequiredField,
                                   "Failure requires V=3");
    }
    if (*fields->v != "3") {
        return fail<FailurePacket>(ErrorCode::UnsupportedVersion);
    }

    FailurePacket failure;
    failure.identifier = header->identifier;
    failure.length = header->length;
    failure.fields = std::move(*fields);
    return failure;
}

Result<Bytes> utf8_to_utf16le(std::string_view utf8) {
    Bytes output;
    output.reserve(utf8.size() * 2);
    std::size_t characters = 0;

    auto append_unit = [&output](std::uint16_t unit) {
        output.push_back(static_cast<std::uint8_t>(unit & 0xFFU));
        output.push_back(static_cast<std::uint8_t>((unit >> 8U) & 0xFFU));
    };

    std::size_t i = 0;
    while (i < utf8.size()) {
        const std::uint8_t first = static_cast<std::uint8_t>(utf8[i]);
        std::uint32_t code_point = 0;
        std::size_t continuation = 0;

        if (first <= 0x7F) {
            code_point = first;
        } else if ((first & 0xE0U) == 0xC0U) {
            code_point = first & 0x1FU;
            continuation = 1;
            if (code_point < 2) {
                return fail<Bytes>(ErrorCode::InvalidPassword);
            }
        } else if ((first & 0xF0U) == 0xE0U) {
            code_point = first & 0x0FU;
            continuation = 2;
        } else if ((first & 0xF8U) == 0xF0U) {
            code_point = first & 0x07U;
            continuation = 3;
        } else {
            return fail<Bytes>(ErrorCode::InvalidPassword);
        }

        if (i + continuation >= utf8.size()) {
            return fail<Bytes>(ErrorCode::InvalidPassword);
        }
        for (std::size_t j = 1; j <= continuation; ++j) {
            const std::uint8_t byte = static_cast<std::uint8_t>(utf8[i + j]);
            if ((byte & 0xC0U) != 0x80U) {
                return fail<Bytes>(ErrorCode::InvalidPassword);
            }
            code_point = (code_point << 6U) | (byte & 0x3FU);
        }

        if (continuation == 2 && code_point < 0x0800U) {
            return fail<Bytes>(ErrorCode::InvalidPassword);
        }
        if (continuation == 3 && code_point < 0x10000U) {
            return fail<Bytes>(ErrorCode::InvalidPassword);
        }
        if (code_point > 0x10FFFFU ||
            (code_point >= 0xD800U && code_point <= 0xDFFFU)) {
            return fail<Bytes>(ErrorCode::InvalidPassword);
        }

        ++characters;
        if (characters > 256) {
            return fail<Bytes>(ErrorCode::PasswordTooLong);
        }

        if (code_point <= 0xFFFFU) {
            append_unit(static_cast<std::uint16_t>(code_point));
        } else {
            code_point -= 0x10000U;
            append_unit(static_cast<std::uint16_t>(
                0xD800U | (code_point >> 10U)));
            append_unit(static_cast<std::uint16_t>(
                0xDC00U | (code_point & 0x03FFU)));
        }
        i += continuation + 1;
    }

    return output;
}

Result<ByteArray16> nt_password_hash_utf16le(ByteView password_utf16le,
                                              const CryptoBackend& crypto) {
    if (!crypto.md4.ready()) {
        return fail<ByteArray16>(ErrorCode::CryptoBackendMissing);
    }
    if (password_utf16le.size > 512) {
        return fail<ByteArray16>(ErrorCode::PasswordTooLong);
    }
    if ((password_utf16le.size % 2U) != 0) {
        return fail<ByteArray16>(ErrorCode::InvalidPassword,
                                 "UTF-16LE password has an odd byte count");
    }

    ByteArray16 hash{};
    if (!digest_md4(crypto, password_utf16le.data, password_utf16le.size,
                    hash)) {
        return fail<ByteArray16>(ErrorCode::CryptoFailure);
    }
    return hash;
}

Result<ByteArray16> nt_password_hash(std::string_view password_utf8,
                                     const CryptoBackend& crypto) {
    auto utf16 = utf8_to_utf16le(password_utf8);
    if (!utf16) {
        return Result<ByteArray16>(utf16.error(), utf16.message());
    }
    return nt_password_hash_utf16le(ByteView::from(*utf16), crypto);
}

Result<ByteArray8> challenge_hash(
    const ByteArray16& peer_challenge,
    const ByteArray16& authenticator_challenge, ByteView user_name,
    const CryptoBackend& crypto) {
    if (!crypto.sha1.ready()) {
        return fail<ByteArray8>(ErrorCode::CryptoBackendMissing);
    }

    const Bytes input =
        concat({ByteView(peer_challenge.data(), peer_challenge.size()),
                ByteView(authenticator_challenge.data(),
                         authenticator_challenge.size()),
                user_name});
    ByteArray20 sha{};
    if (!digest_sha1(crypto, input.data(), input.size(), sha)) {
        return fail<ByteArray8>(ErrorCode::CryptoFailure);
    }

    ByteArray8 result{};
    std::memcpy(result.data(), sha.data(), result.size());
    return result;
}

Result<ByteArray24> challenge_response(const ByteArray8& challenge,
                                       const ByteArray16& password_hash,
                                       const CryptoBackend& crypto) {
    if (!crypto.des_encrypt.ready()) {
        return fail<ByteArray24>(ErrorCode::CryptoBackendMissing);
    }

    std::array<std::uint8_t, 21> padded{};
    std::memcpy(padded.data(), password_hash.data(), password_hash.size());

    ByteArray24 response{};
    for (std::size_t block = 0; block < 3; ++block) {
        std::uint8_t key[8]{};
        expand_des_key(padded.data() + block * 7, key);
        if (!crypto.des_encrypt(key, challenge.data(),
                                response.data() + block * 8)) {
            return fail<ByteArray24>(ErrorCode::CryptoFailure);
        }
    }
    return response;
}

Result<NtResponse> generate_nt_response_from_hash(
    const ByteArray16& authenticator_challenge,
    const ByteArray16& peer_challenge, ByteView user_name,
    const ByteArray16& password_hash, const CryptoBackend& crypto) {
    auto challenge =
        challenge_hash(peer_challenge, authenticator_challenge, user_name,
                       crypto);
    if (!challenge) {
        return Result<NtResponse>(challenge.error(), challenge.message());
    }

    auto response = challenge_response(*challenge, password_hash, crypto);
    if (!response) {
        return Result<NtResponse>(response.error(), response.message());
    }

    NtResponse result;
    result.challenge = *challenge;
    result.nt_response = *response;
    return result;
}

Result<NtResponse> generate_nt_response(
    const ByteArray16& authenticator_challenge,
    const ByteArray16& peer_challenge, ByteView user_name,
    std::string_view password_utf8, const CryptoBackend& crypto) {
    auto hash = nt_password_hash(password_utf8, crypto);
    if (!hash) {
        return Result<NtResponse>(hash.error(), hash.message());
    }
    return generate_nt_response_from_hash(
        authenticator_challenge, peer_challenge, user_name, *hash, crypto);
}

Result<AuthenticatorResponse> generate_authenticator_response(
    const ByteArray16& password_hash_hash,
    const ByteArray24& nt_response, const ByteArray8& challenge,
    const CryptoBackend& crypto) {
    if (!crypto.sha1.ready()) {
        return fail<AuthenticatorResponse>(ErrorCode::CryptoBackendMissing);
    }

    const Bytes digest1_input =
        concat({ByteView(password_hash_hash.data(), password_hash_hash.size()),
                ByteView(nt_response.data(), nt_response.size()),
                ByteView(reinterpret_cast<const std::uint8_t*>(
                             kAuthenticatorMagic1),
                         sizeof(kAuthenticatorMagic1) - 1)});
    ByteArray20 digest1{};
    if (!digest_sha1(crypto, digest1_input.data(), digest1_input.size(),
                     digest1)) {
        return fail<AuthenticatorResponse>(ErrorCode::CryptoFailure);
    }

    const Bytes digest2_input =
        concat({ByteView(digest1.data(), digest1.size()),
                ByteView(challenge.data(), challenge.size()),
                ByteView(reinterpret_cast<const std::uint8_t*>(
                             kAuthenticatorMagic2),
                         sizeof(kAuthenticatorMagic2) - 1)});
    AuthenticatorResponse result;
    if (!digest_sha1(crypto, digest2_input.data(), digest2_input.size(),
                     result.digest)) {
        return fail<AuthenticatorResponse>(ErrorCode::CryptoFailure);
    }

    result.text = "S=";
    result.text +=
        upper_hex(result.digest.data(), result.digest.size());
    return result;
}

Result<AuthenticatorResponse> generate_authenticator_response(
    const ByteArray24& nt_response, const ByteArray16& peer_challenge,
    const ByteArray16& authenticator_challenge, ByteView user_name,
    std::string_view password_utf8, const CryptoBackend& crypto) {
    auto password_hash = nt_password_hash(password_utf8, crypto);
    if (!password_hash) {
        return Result<AuthenticatorResponse>(password_hash.error(),
                                             password_hash.message());
    }

    ByteArray16 password_hash_hash{};
    if (!digest_md4(crypto, password_hash->data(), password_hash->size(),
                    password_hash_hash)) {
        return fail<AuthenticatorResponse>(ErrorCode::CryptoFailure);
    }

    auto challenge =
        challenge_hash(peer_challenge, authenticator_challenge, user_name,
                       crypto);
    if (!challenge) {
        return Result<AuthenticatorResponse>(challenge.error(),
                                             challenge.message());
    }

    return generate_authenticator_response(password_hash_hash, nt_response,
                                           *challenge, crypto);
}

Result<ByteArray16> get_master_key(const ByteArray16& password_hash_hash,
                                   const ByteArray24& nt_response,
                                   const CryptoBackend& crypto) {
    if (!crypto.sha1.ready()) {
        return fail<ByteArray16>(ErrorCode::CryptoBackendMissing);
    }

    const Bytes input =
        concat({ByteView(password_hash_hash.data(), password_hash_hash.size()),
                ByteView(nt_response.data(), nt_response.size()),
                ByteView(reinterpret_cast<const std::uint8_t*>(
                             kMasterKeyMagic),
                         sizeof(kMasterKeyMagic) - 1)});
    ByteArray20 digest{};
    if (!digest_sha1(crypto, input.data(), input.size(), digest)) {
        return fail<ByteArray16>(ErrorCode::CryptoFailure);
    }

    ByteArray16 master_key{};
    std::memcpy(master_key.data(), digest.data(), master_key.size());
    return master_key;
}

namespace {

Result<std::array<std::uint8_t, kSessionKeyLength>> derive_one_session_key(
    const ByteArray16& master_key, const char* magic,
    const CryptoBackend& crypto) {
    constexpr std::size_t kPaddingLength = 40;
    std::array<std::uint8_t, kPaddingLength> padding1{};
    std::array<std::uint8_t, kPaddingLength> padding2{};
    padding2.fill(0xF2);

    const Bytes input =
        concat({ByteView(master_key.data(), master_key.size()),
                ByteView(padding1.data(), padding1.size()),
                ByteView(reinterpret_cast<const std::uint8_t*>(magic),
                         std::strlen(magic)),
                ByteView(padding2.data(), padding2.size())});
    ByteArray20 digest{};
    if (!digest_sha1(crypto, input.data(), input.size(), digest)) {
        return fail<std::array<std::uint8_t, kSessionKeyLength>>(
            ErrorCode::CryptoFailure);
    }

    std::array<std::uint8_t, kSessionKeyLength> key{};
    std::memcpy(key.data(), digest.data(), key.size());
    return key;
}

}  // namespace

Result<SessionKeys> derive_session_keys(const ByteArray16& master_key,
                                        const CryptoBackend& crypto) {
    if (!crypto.sha1.ready()) {
        return fail<SessionKeys>(ErrorCode::CryptoBackendMissing);
    }

    auto client_to_server =
        derive_one_session_key(master_key, kClientSendMagic, crypto);
    if (!client_to_server) {
        return Result<SessionKeys>(client_to_server.error(),
                                   client_to_server.message());
    }
    auto server_to_client =
        derive_one_session_key(master_key, kServerSendMagic, crypto);
    if (!server_to_client) {
        return Result<SessionKeys>(server_to_client.error(),
                                   server_to_client.message());
    }

    SessionKeys keys;
    keys.client_to_server = *client_to_server;
    keys.server_to_client = *server_to_client;
    return keys;
}

bool constant_time_equal(const std::uint8_t* left, const std::uint8_t* right,
                         std::size_t size) noexcept {
    if (left == nullptr || right == nullptr) {
        return false;
    }
    volatile std::uint8_t difference = 0;
    for (std::size_t i = 0; i < size; ++i) {
        difference = static_cast<std::uint8_t>(difference | (left[i] ^ right[i]));
    }
    return difference == 0;
}

struct ReplayGuard::Impl {
    explicit Impl(std::size_t maximum) : max_entries(maximum) {}

    mutable std::mutex mutex;
    std::unordered_set<ByteArray16, Key16Hash, Key16Equal> seen;
    std::size_t max_entries = 0;
};

ReplayGuard::ReplayGuard(std::size_t max_entries)
    : impl_(std::make_unique<Impl>(max_entries)) {}

ReplayGuard::~ReplayGuard() = default;

ErrorCode ReplayGuard::check_and_record(
    const ByteArray16& authenticator_challenge,
    const ByteArray16& peer_challenge) {
    if (constant_time_equal(authenticator_challenge.data(),
                            peer_challenge.data(),
                            authenticator_challenge.size())) {
        return ErrorCode::ReflectionDetected;
    }

    std::lock_guard<std::mutex> lock(impl_->mutex);
    const bool auth_seen = impl_->seen.find(authenticator_challenge) !=
                           impl_->seen.end();
    const bool peer_seen =
        impl_->seen.find(peer_challenge) != impl_->seen.end();
    if (auth_seen || peer_seen) {
        return ErrorCode::ReplayDetected;
    }

    const std::size_t additions = 2;
    if (impl_->seen.size() + additions > impl_->max_entries) {
        return ErrorCode::ReplayCapacityExceeded;
    }

    impl_->seen.insert(authenticator_challenge);
    impl_->seen.insert(peer_challenge);
    return ErrorCode::None;
}

void ReplayGuard::reset() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->seen.clear();
}

std::size_t ReplayGuard::size() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->seen.size();
}

struct HandshakeVerifier::Impl {
    Impl(CryptoBackend backend, std::shared_ptr<ReplayGuard> guard)
        : crypto(backend),
          replay(guard ? std::move(guard)
                       : std::make_shared<ReplayGuard>()) {}

    CryptoBackend crypto;
    std::shared_ptr<ReplayGuard> replay;
    HandshakeState state = HandshakeState::Idle;
    std::optional<ChallengePacket> challenge;
    std::optional<ResponsePacket> response;
    std::optional<VerifiedResponse> verified;
};

HandshakeVerifier::HandshakeVerifier(CryptoBackend crypto,
                                     std::shared_ptr<ReplayGuard> replay_guard)
    : impl_(std::make_unique<Impl>(crypto, std::move(replay_guard))) {}

HandshakeVerifier::HandshakeVerifier(CryptoBackend crypto,
                                     ReplayGuard& replay_guard)
    : impl_(std::make_unique<Impl>(
          crypto, std::shared_ptr<ReplayGuard>(
                      &replay_guard, [](ReplayGuard*) noexcept {}))) {}

HandshakeVerifier::HandshakeVerifier(HandshakeVerifier&&) noexcept = default;

HandshakeVerifier& HandshakeVerifier::operator=(
    HandshakeVerifier&&) noexcept = default;

HandshakeVerifier::~HandshakeVerifier() = default;

Result<ChallengePacket> HandshakeVerifier::accept_challenge(ByteView packet) {
    if (impl_->state != HandshakeState::Idle) {
        return fail<ChallengePacket>(ErrorCode::InvalidState);
    }

    auto parsed = parse_challenge(packet);
    if (!parsed) {
        return parsed;
    }
    impl_->challenge = *parsed;
    impl_->state = HandshakeState::ChallengeReceived;
    return parsed;
}

Result<VerifiedResponse> HandshakeVerifier::accept_response_hash(
    ByteView packet, const ByteArray16& password_hash) {
    if (impl_->state != HandshakeState::ChallengeReceived ||
        !impl_->challenge) {
        return fail<VerifiedResponse>(ErrorCode::InvalidState);
    }
    if (!impl_->crypto.ready()) {
        return fail<VerifiedResponse>(ErrorCode::CryptoBackendMissing);
    }

    auto parsed = parse_response(packet);
    if (!parsed) {
        return Result<VerifiedResponse>(parsed.error(), parsed.message());
    }
    if (parsed->identifier != impl_->challenge->identifier) {
        return fail<VerifiedResponse>(ErrorCode::IdentifierMismatch);
    }

    const std::string& effective_name =
        parsed->name.empty() ? impl_->challenge->name : parsed->name;
    const std::string user_name = user_name_without_domain(effective_name);
    if (user_name.empty()) {
        return fail<VerifiedResponse>(ErrorCode::EmptyName);
    }

    auto challenge =
        challenge_hash(parsed->peer_challenge,
                       impl_->challenge->authenticator_challenge,
                       ByteView::from(user_name), impl_->crypto);
    if (!challenge) {
        return Result<VerifiedResponse>(challenge.error(),
                                        challenge.message());
    }
    auto expected_response =
        challenge_response(*challenge, password_hash, impl_->crypto);
    if (!expected_response) {
        return Result<VerifiedResponse>(expected_response.error(),
                                        expected_response.message());
    }
    if (!constant_time_equal(expected_response->data(),
                            parsed->nt_response.data(),
                            expected_response->size())) {
        return fail<VerifiedResponse>(ErrorCode::AuthenticationFailed);
    }

    ByteArray16 password_hash_hash{};
    if (!digest_md4(impl_->crypto, password_hash.data(), password_hash.size(),
                    password_hash_hash)) {
        return fail<VerifiedResponse>(ErrorCode::CryptoFailure);
    }

    auto authenticator_response = generate_authenticator_response(
        password_hash_hash, parsed->nt_response, *challenge, impl_->crypto);
    if (!authenticator_response) {
        return Result<VerifiedResponse>(authenticator_response.error(),
                                        authenticator_response.message());
    }

    auto master_key = get_master_key(password_hash_hash,
                                     parsed->nt_response, impl_->crypto);
    if (!master_key) {
        return Result<VerifiedResponse>(master_key.error(),
                                        master_key.message());
    }

    auto session_keys =
        derive_session_keys(*master_key, impl_->crypto);
    if (!session_keys) {
        return Result<VerifiedResponse>(session_keys.error(),
                                        session_keys.message());
    }

    const ErrorCode replay_result = impl_->replay->check_and_record(
        impl_->challenge->authenticator_challenge, parsed->peer_challenge);
    if (replay_result != ErrorCode::None) {
        return fail<VerifiedResponse>(replay_result);
    }

    VerifiedResponse verified;
    verified.user_name = user_name;
    verified.challenge = *challenge;
    verified.password_hash = password_hash;
    verified.password_hash_hash = password_hash_hash;
    verified.expected_authenticator_response =
        authenticator_response->digest;
    verified.expected_authenticator_response_text =
        authenticator_response->text;
    verified.master_key = *master_key;
    verified.session_keys = *session_keys;

    impl_->response = *parsed;
    impl_->verified = verified;
    impl_->state = HandshakeState::ResponseVerified;
    return verified;
}

Result<VerifiedResponse> HandshakeVerifier::accept_response(
    ByteView packet, std::string_view password_utf8) {
    if (impl_->state != HandshakeState::ChallengeReceived ||
        !impl_->challenge) {
        return fail<VerifiedResponse>(ErrorCode::InvalidState);
    }
    if (!impl_->crypto.ready()) {
        return fail<VerifiedResponse>(ErrorCode::CryptoBackendMissing);
    }
    auto hash = nt_password_hash(password_utf8, impl_->crypto);
    if (!hash) {
        return Result<VerifiedResponse>(hash.error(), hash.message());
    }
    return accept_response_hash(packet, *hash);
}

Result<AuthenticatedSession> HandshakeVerifier::accept_success(ByteView packet) {
    if (impl_->state != HandshakeState::ResponseVerified ||
        !impl_->verified || !impl_->challenge || !impl_->response) {
        return fail<AuthenticatedSession>(ErrorCode::InvalidState);
    }

    auto parsed = parse_success(packet);
    if (!parsed) {
        return Result<AuthenticatedSession>(parsed.error(), parsed.message());
    }
    if (parsed->identifier != impl_->challenge->identifier) {
        return fail<AuthenticatedSession>(ErrorCode::IdentifierMismatch);
    }
    if (!constant_time_equal(
            parsed->authenticator_response.data(),
            impl_->verified->expected_authenticator_response.data(),
            parsed->authenticator_response.size())) {
        impl_->state = HandshakeState::Failed;
        return fail<AuthenticatedSession>(
            ErrorCode::AuthenticatorResponseMismatch);
    }

    AuthenticatedSession session;
    session.identifier = parsed->identifier;
    session.user_name = impl_->verified->user_name;
    session.nt_response = impl_->response->nt_response;
    session.master_key = impl_->verified->master_key;
    session.session_keys = impl_->verified->session_keys;
    session.authenticator_response = parsed->authenticator_response;
    impl_->state = HandshakeState::Succeeded;
    return session;
}

Result<FailurePacket> HandshakeVerifier::accept_failure(ByteView packet) {
    if (impl_->state != HandshakeState::ChallengeReceived &&
        impl_->state != HandshakeState::ResponseVerified) {
        return fail<FailurePacket>(ErrorCode::InvalidState);
    }

    auto parsed = parse_failure(packet);
    if (!parsed) {
        return parsed;
    }
    if (impl_->challenge &&
        parsed->identifier != impl_->challenge->identifier) {
        return fail<FailurePacket>(ErrorCode::IdentifierMismatch);
    }

    impl_->state = HandshakeState::Failed;
    return parsed;
}

HandshakeState HandshakeVerifier::state() const noexcept {
    return impl_->state;
}

const CryptoBackend& HandshakeVerifier::crypto() const noexcept {
    return impl_->crypto;
}

ReplayGuard& HandshakeVerifier::replay_guard() {
    return *impl_->replay;
}

const ReplayGuard& HandshakeVerifier::replay_guard() const {
    return *impl_->replay;
}

Result<AuthenticatedSession> verify_handshake(
    ByteView challenge_packet, ByteView response_packet,
    ByteView success_packet, std::string_view password_utf8,
    const CryptoBackend& crypto, ReplayGuard& replay_guard) {
    HandshakeVerifier verifier(crypto, replay_guard);

    auto challenge = verifier.accept_challenge(challenge_packet);
    if (!challenge) {
        return Result<AuthenticatedSession>(challenge.error(),
                                            challenge.message());
    }

    auto response = verifier.accept_response(response_packet, password_utf8);
    if (!response) {
        return Result<AuthenticatedSession>(response.error(),
                                            response.message());
    }

    auto session = verifier.accept_success(success_packet);
    if (!session) {
        return session;
    }
    return session;
}

}  // namespace mschapv2
