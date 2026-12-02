#include "mikey/crypto.hpp"
#include "mikey/mikey.hpp"

#include <algorithm>
#include <cstddef>
#include <ctime>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>

namespace mikey {
namespace {

constexpr std::uint32_t kPskEncrConstant = 0x150533E1U;
constexpr std::uint32_t kPskAuthConstant = 0x2D22AC75U;
constexpr std::uint32_t kPskSaltConstant = 0x29B88916U;
constexpr std::uint32_t kTgkEncrConstant = 0x15798CEFU;
constexpr std::uint32_t kTgkAuthConstant = 0x1B5C7973U;
constexpr std::uint32_t kTgkSaltConstant = 0x39A2C14BU;
constexpr std::uint64_t kNtpUnixEpochOffset = 2208988800ULL;
constexpr std::size_t kSha256Length = 32;

std::uint16_t load_be16(const std::uint8_t* data) {
    return static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(data[0]) << 8U) |
        static_cast<std::uint16_t>(data[1]));
}

std::uint32_t load_be32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint64_t load_be64(const std::uint8_t* data) {
    return (static_cast<std::uint64_t>(load_be32(data)) << 32U) |
           static_cast<std::uint64_t>(load_be32(data + 4));
}

void append_be32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24U));
    out.push_back(static_cast<std::uint8_t>(value >> 16U));
    out.push_back(static_cast<std::uint8_t>(value >> 8U));
    out.push_back(static_cast<std::uint8_t>(value));
}

void append_be64(Bytes& out, std::uint64_t value) {
    append_be32(out, static_cast<std::uint32_t>(value >> 32U));
    append_be32(out, static_cast<std::uint32_t>(value));
}

Status fail(ErrorCode code, std::size_t offset, std::string detail) {
    return Status{code, offset, std::move(detail)};
}

bool constant_time_equal(ByteView lhs, ByteView rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < lhs.size(); ++i) {
        difference = static_cast<std::uint8_t>(
            difference | static_cast<std::uint8_t>(lhs[i] ^ rhs[i]));
    }
    return difference == 0;
}

std::string bytes_as_key(ByteView value) {
    return std::string(reinterpret_cast<const char*>(value.data()),
                       value.size());
}

Bytes timestamp_value_bytes(const TimestampPayload& timestamp) {
    Bytes out;
    out.reserve(8);
    if (timestamp.type == TimestampType::Counter) {
        append_be32(out, static_cast<std::uint32_t>(timestamp.value));
    } else {
        append_be64(out, timestamp.value);
    }
    return out;
}

Bytes typed_timestamp_value_bytes(const TimestampPayload& timestamp) {
    Bytes out;
    out.reserve(9);
    out.push_back(static_cast<std::uint8_t>(timestamp.type));
    const Bytes value = timestamp_value_bytes(timestamp);
    out.insert(out.end(), value.begin(), value.end());
    return out;
}

Bytes make_derivation_input(std::uint32_t constant, std::uint32_t csb_id,
                            ByteView rand) {
    Bytes input;
    input.reserve(8 + rand.size());
    append_be32(input, constant);
    append_be32(input, csb_id);
    input.insert(input.end(), rand.begin(), rand.end());
    return input;
}

Bytes make_named_input(ByteView psk, ByteView label, std::uint32_t csb_id,
                       ByteView rand) {
    (void)psk;
    Bytes input;
    input.reserve(label.size() + 1 + 4 + rand.size());
    input.insert(input.end(), label.begin(), label.end());
    input.push_back(0);
    append_be32(input, csb_id);
    input.insert(input.end(), rand.begin(), rand.end());
    return input;
}

Result<Bytes> invoke_hmac(const CryptoCallbacks& crypto, ByteView key,
                          ByteView input, std::size_t offset) {
    if (!crypto.hmac_sha256) {
        return fail(ErrorCode::InvalidArgument, offset,
                    "HMAC-SHA256 callback is not configured");
    }
    try {
        Bytes mac = crypto.hmac_sha256(key, input);
        if (mac.size() != kSha256Length) {
            return fail(ErrorCode::CryptoCallbackFailed, offset,
                        "HMAC-SHA256 callback did not return 32 bytes");
        }
        return mac;
    } catch (...) {
        return fail(ErrorCode::CryptoCallbackFailed, offset,
                    "HMAC-SHA256 callback threw an exception");
    }
}

Result<Bytes> invoke_aes_ctr(const CryptoCallbacks& crypto, ByteView key,
                             ByteView iv, ByteView input, std::size_t offset) {
    if (!crypto.aes_ctr) {
        return fail(ErrorCode::InvalidArgument, offset,
                    "AES-CTR callback is not configured");
    }
    try {
        Bytes output = crypto.aes_ctr(key, iv, input);
        if (output.size() != input.size()) {
            return fail(ErrorCode::CryptoCallbackFailed, offset,
                        "AES-CTR callback returned an unexpected length");
        }
        return output;
    } catch (...) {
        return fail(ErrorCode::CryptoCallbackFailed, offset,
                    "AES-CTR callback threw an exception");
    }
}

std::vector<Bytes> make_aes_iv_candidates(
    ByteView salt_key, DerivationMode mode, std::uint32_t csb_id,
    const TimestampPayload& timestamp) {
    Bytes rfc_iv(16, 0);
    Bytes mask(14, 0);
    mask[2] = static_cast<std::uint8_t>(csb_id >> 24U);
    mask[3] = static_cast<std::uint8_t>(csb_id >> 16U);
    mask[4] = static_cast<std::uint8_t>(csb_id >> 8U);
    mask[5] = static_cast<std::uint8_t>(csb_id);
    if (timestamp.type == TimestampType::Counter) {
        mask[10] = static_cast<std::uint8_t>(timestamp.value >> 24U);
        mask[11] = static_cast<std::uint8_t>(timestamp.value >> 16U);
        mask[12] = static_cast<std::uint8_t>(timestamp.value >> 8U);
        mask[13] = static_cast<std::uint8_t>(timestamp.value);
    } else {
        for (std::size_t i = 0; i < 8; ++i) {
            mask[6 + i] = static_cast<std::uint8_t>(
                timestamp.value >> (56U - static_cast<unsigned>(i) * 8U));
        }
    }
    for (std::size_t i = 0; i < 14; ++i) {
        const std::uint8_t salt = i < salt_key.size() ? salt_key[i] : 0;
        rfc_iv[i] = static_cast<std::uint8_t>(salt ^ mask[i]);
    }

    Bytes simple_iv(16, 0);
    const std::size_t copied =
        std::min<std::size_t>(salt_key.size(), 14);
    std::copy_n(salt_key.data(), copied, simple_iv.data());

    std::vector<Bytes> candidates;
    if (mode != DerivationMode::NamedLabels) {
        candidates.push_back(std::move(rfc_iv));
        if (simple_iv != candidates.front()) {
            candidates.push_back(std::move(simple_iv));
        }
    } else {
        candidates.push_back(std::move(simple_iv));
        if (rfc_iv != candidates.front()) {
            candidates.push_back(std::move(rfc_iv));
        }
    }
    return candidates;
}

Result<DerivedKeys> derive_one(ByteView psk, std::uint32_t csb_id,
                               ByteView rand, const KeyLengths& lengths,
                               DerivationMode mode,
                               const CryptoCallbacks& crypto) {
    if (psk.empty()) {
        return fail(ErrorCode::InvalidArgument, 0, "PSK must not be empty");
    }
    if (rand.size() < 16) {
        return fail(ErrorCode::InvalidRand, 0,
                    "RAND must contain at least 16 bytes");
    }
    if (lengths.encr_key == 0 || lengths.encr_key > kSha256Length ||
        lengths.auth_key == 0 || lengths.auth_key > kSha256Length ||
        lengths.salt_key == 0 || lengths.salt_key > kSha256Length) {
        return fail(ErrorCode::InvalidArgument, 0,
                    "derived key lengths must be in the range 1..32 bytes");
    }

    const bool named = mode == DerivationMode::NamedLabels;
    const bool tgk = mode == DerivationMode::Rfc3830TgkConstants;
    const auto derive = [&](std::uint32_t psk_constant,
                            std::uint32_t tgk_constant, ByteView label,
                            std::size_t length) -> Result<Bytes> {
        Bytes input;
        if (named) {
            input = make_named_input(psk, label, csb_id, rand);
        } else {
            input = make_derivation_input(
                tgk ? tgk_constant : psk_constant, csb_id, rand);
        }
        auto mac = invoke_hmac(crypto, psk, input, 0);
        if (!mac) {
            return mac.status;
        }
        mac->resize(length);
        return std::move(*mac);
    };

    auto encr = derive(kPskEncrConstant, kTgkEncrConstant,
                       ByteView("encr_key"), lengths.encr_key);
    if (!encr) {
        return encr.status;
    }
    auto auth = derive(kPskAuthConstant, kTgkAuthConstant,
                       ByteView("auth_key"), lengths.auth_key);
    if (!auth) {
        return auth.status;
    }
    auto salt = derive(kPskSaltConstant, kTgkSaltConstant,
                       ByteView("salt_key"), lengths.salt_key);
    if (!salt) {
        return salt.status;
    }

    DerivedKeys keys;
    keys.encr_key = std::move(*encr);
    keys.auth_key = std::move(*auth);
    keys.salt_key = std::move(*salt);
    keys.mode = mode;
    return keys;
}

Status validate_timestamp(const TimestampPayload& timestamp,
                          std::uint64_t now_unix_seconds,
                          std::chrono::seconds clock_skew) {
    if (timestamp.type == TimestampType::Counter) {
        return Status::success();
    }
    if (timestamp.type != TimestampType::NtpUtc) {
        return fail(ErrorCode::InvalidTimestamp, timestamp.offset,
                    "only 64-bit NTP-UTC or 32-bit COUNTER is accepted");
    }

    const std::int64_t now_ntp = static_cast<std::int64_t>(now_unix_seconds) +
                                 static_cast<std::int64_t>(
                                     kNtpUnixEpochOffset);
    const std::int64_t message_ntp =
        static_cast<std::int64_t>(timestamp.ntp_seconds());
    const std::int64_t skew = static_cast<std::int64_t>(clock_skew.count());
    if (message_ntp < now_ntp - skew || message_ntp > now_ntp + skew) {
        return fail(ErrorCode::TimestampOutOfWindow, timestamp.offset,
                    "NTP-UTC timestamp is outside the allowed clock skew");
    }
    return Status::success();
}

Status validate_security_policies(const VerifierConfig& config,
                                  const ParsedMessage& message) {
    const KemacPayload& kemac = *message.kemac;
    for (const auto& policy : message.security_policies) {
        if (policy.protocol_type != config.required_protocol_type) {
            return fail(ErrorCode::SecurityPolicyMismatch, policy.offset,
                        "security policy protocol does not match the host");
        }
        if (policy.params.empty()) {
            return fail(ErrorCode::InvalidSecurityPolicy, policy.offset,
                        "security policy has no parameters");
        }
        for (const auto& param : policy.params) {
            if (param.value.empty()) {
                return fail(ErrorCode::InvalidSecurityPolicy, policy.offset,
                            "empty security policy parameter");
            }
            if (param.type == 0) {
                const std::uint8_t algorithm = param.value.front();
                if (algorithm == 0 &&
                    config.reject_null_security_policy) {
                    return fail(ErrorCode::NullSecurityPolicyAlgorithm,
                                policy.offset,
                                "SRTP policy requests NULL encryption");
                }
                if (algorithm != kemac.encr_alg) {
                    return fail(ErrorCode::SecurityPolicyMismatch,
                                policy.offset,
                                "SP encryption algorithm does not match KEMAC");
                }
            } else if (param.type == 2 && param.value.front() == 0 &&
                       config.reject_null_security_policy) {
                return fail(ErrorCode::NullSecurityPolicyAlgorithm,
                            policy.offset,
                            "SRTP policy requests NULL authentication");
            }
        }
        if (config.policy_validator) {
            const Status status = config.policy_validator(policy, kemac);
            if (!status) {
                return status;
            }
        }
    }
    return Status::success();
}

Result<std::vector<KeyData>> parse_key_data(
    ByteView plaintext, const ParseLimits& limits, const VerifierConfig& config,
    std::uint64_t now_unix_seconds) {
    if (plaintext.empty()) {
        return fail(ErrorCode::InvalidKeyData, 0,
                    "decrypted key data is empty");
    }

    std::vector<KeyData> keys;
    std::size_t cursor = 0;
    while (cursor < plaintext.size()) {
        if (plaintext.size() - cursor < 3) {
            return fail(ErrorCode::InvalidKeyData, cursor,
                        "truncated Key Data sub-payload header");
        }
        const std::uint8_t type_and_kv = plaintext[cursor];
        const std::uint8_t type =
            static_cast<std::uint8_t>(type_and_kv >> 4U);
        const std::uint8_t kv =
            static_cast<std::uint8_t>(type_and_kv & 0x0fU);
        const std::uint16_t length = load_be16(plaintext.data() + cursor + 1);
        const std::size_t body_offset = cursor + 3;
        if (length > plaintext.size() - body_offset) {
            return fail(ErrorCode::InvalidKeyData, cursor,
                        "Key Data length exceeds the decrypted buffer");
        }
        ByteView body(plaintext.data() + body_offset, length);
        if (type > 3) {
            return fail(ErrorCode::UnsupportedKeyType, cursor,
                        "unsupported Key Data type");
        }

        KeyData key;
        key.type = type;
        key.kv = kv;
        std::size_t metadata = 0;
        if (kv == 0) {
            metadata = 0;
        } else if (kv == 1) {
            if (body.size() < 4) {
                return fail(ErrorCode::InvalidKeyValidity, cursor,
                            "KV=SPI requires a 4-byte SPI");
            }
            key.spi = load_be32(body.data());
            metadata = 4;
        } else if (kv == 2) {
            if (body.size() < 8) {
                return fail(ErrorCode::InvalidKeyValidity, cursor,
                            "KV=Interval requires valid-from/valid-until");
            }
            const std::uint32_t from = load_be32(body.data());
            const std::uint32_t until = load_be32(body.data() + 4);
            if (from > until) {
                return fail(ErrorCode::InvalidKeyValidity, cursor,
                            "key validity interval is inverted");
            }
            key.valid_from = from;
            key.valid_until = until;
            metadata = 8;
            if (config.validate_key_validity) {
                if (now_unix_seconds < from) {
                    return fail(ErrorCode::KeyNotYetValid, cursor,
                                "key validity interval has not started");
                }
                if (now_unix_seconds > until) {
                    return fail(ErrorCode::KeyExpired, cursor,
                                "key validity interval has expired");
                }
            }
        } else {
            return fail(ErrorCode::UnsupportedKeyValidity, cursor,
                        "unsupported KV type");
        }

        const std::size_t key_length = body.size() - metadata;
        if (key_length < 16 || key_length > limits.max_key_data_bytes) {
            return fail(ErrorCode::InvalidKeyLength, cursor,
                        "key length is outside the configured bounds");
        }
        key.key.assign(body.data() + metadata, body.data() + body.size());
        keys.push_back(std::move(key));
        cursor = body_offset + length;
    }
    if (keys.empty()) {
        return fail(ErrorCode::InvalidKeyData, 0,
                    "no Key Data sub-payloads were decoded");
    }
    return keys;
}

struct SessionKey {
    std::string initiator;
    std::uint32_t csb_id = 0;

    bool operator<(const SessionKey& other) const {
        if (initiator != other.initiator) {
            return initiator < other.initiator;
        }
        return csb_id < other.csb_id;
    }
};

}  // namespace

const char* error_code_name(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok: return "Ok";
        case ErrorCode::InvalidArgument: return "InvalidArgument";
        case ErrorCode::MessageTooLarge: return "MessageTooLarge";
        case ErrorCode::Truncated: return "Truncated";
        case ErrorCode::UnsupportedVersion: return "UnsupportedVersion";
        case ErrorCode::UnsupportedDataType: return "UnsupportedDataType";
        case ErrorCode::InvalidCommonHeader: return "InvalidCommonHeader";
        case ErrorCode::UnsupportedCsIdMap: return "UnsupportedCsIdMap";
        case ErrorCode::PayloadChainTruncated:
            return "PayloadChainTruncated";
        case ErrorCode::PayloadChainMismatch:
            return "PayloadChainMismatch";
        case ErrorCode::InvalidPayloadLength:
            return "InvalidPayloadLength";
        case ErrorCode::TrailingData: return "TrailingData";
        case ErrorCode::UnknownPayload: return "UnknownPayload";
        case ErrorCode::DuplicatePayload: return "DuplicatePayload";
        case ErrorCode::MissingPayload: return "MissingPayload";
        case ErrorCode::PayloadOrder: return "PayloadOrder";
        case ErrorCode::InvalidTimestamp: return "InvalidTimestamp";
        case ErrorCode::TimestampOutOfWindow:
            return "TimestampOutOfWindow";
        case ErrorCode::ReplayDetected: return "ReplayDetected";
        case ErrorCode::ReplayTypeChanged: return "ReplayTypeChanged";
        case ErrorCode::ReplayCacheFull: return "ReplayCacheFull";
        case ErrorCode::MissingInitiatorId: return "MissingInitiatorId";
        case ErrorCode::MissingResponderId: return "MissingResponderId";
        case ErrorCode::InvalidIdentity: return "InvalidIdentity";
        case ErrorCode::InvalidRand: return "InvalidRand";
        case ErrorCode::InvalidSecurityPolicy:
            return "InvalidSecurityPolicy";
        case ErrorCode::NullSecurityPolicyAlgorithm:
            return "NullSecurityPolicyAlgorithm";
        case ErrorCode::SecurityPolicyMismatch:
            return "SecurityPolicyMismatch";
        case ErrorCode::UnsupportedPrf: return "UnsupportedPrf";
        case ErrorCode::UnsupportedEncryption:
            return "UnsupportedEncryption";
        case ErrorCode::NullEncryption: return "NullEncryption";
        case ErrorCode::UnsupportedMac: return "UnsupportedMac";
        case ErrorCode::NullMac: return "NullMac";
        case ErrorCode::InvalidMacLength: return "InvalidMacLength";
        case ErrorCode::MacVerificationFailed:
            return "MacVerificationFailed";
        case ErrorCode::CryptoCallbackFailed:
            return "CryptoCallbackFailed";
        case ErrorCode::DecryptionFailed: return "DecryptionFailed";
        case ErrorCode::InvalidKeyData: return "InvalidKeyData";
        case ErrorCode::UnsupportedKeyType: return "UnsupportedKeyType";
        case ErrorCode::UnsupportedKeyValidity:
            return "UnsupportedKeyValidity";
        case ErrorCode::InvalidKeyValidity: return "InvalidKeyValidity";
        case ErrorCode::KeyNotYetValid: return "KeyNotYetValid";
        case ErrorCode::KeyExpired: return "KeyExpired";
        case ErrorCode::InvalidKeyLength: return "InvalidKeyLength";
        case ErrorCode::NoVerificationState: return "NoVerificationState";
        case ErrorCode::VerificationNotRequested:
            return "VerificationNotRequested";
        case ErrorCode::CrossSessionMismatch:
            return "CrossSessionMismatch";
        case ErrorCode::VerificationFailed: return "VerificationFailed";
    }
    return "UnknownError";
}

const SpParam* SecurityPolicy::find(std::uint8_t type) const noexcept {
    for (const auto& param : params) {
        if (param.type == type) {
            return &param;
        }
    }
    return nullptr;
}

const IdPayload* ParsedMessage::initiator_identity() const noexcept {
    if (ids.empty()) {
        return nullptr;
    }
    if (header.data_type == kDataTypeInitiator) {
        return ids.size() >= 2 ? &ids.front() : nullptr;
    }
    return &ids.back();
}

const IdPayload* ParsedMessage::responder_identity() const noexcept {
    if (ids.empty()) {
        return nullptr;
    }
    if (header.data_type == kDataTypeInitiator) {
        return &ids.back();
    }
    return ids.size() >= 2 ? &ids.front() : nullptr;
}

Result<ParsedMessage> parse_message(ByteView message,
                                    const ParseLimits& limits) {
    if (message.size() > limits.max_message_size) {
        return fail(ErrorCode::MessageTooLarge, 0,
                    "message exceeds max_message_size");
    }
    if (message.size() < 10) {
        return fail(ErrorCode::Truncated, message.size(),
                    "truncated MIKEY common header");
    }

    ParsedMessage parsed;
    parsed.raw = message.to_bytes();
    parsed.header.version = message[0];
    parsed.header.data_type = message[1];
    parsed.header.next_payload = message[2];
    const std::uint8_t flags = message[3];
    parsed.header.verification_requested = (flags & 0x80U) != 0;
    parsed.header.prf_func = static_cast<std::uint8_t>(flags & 0x7fU);
    parsed.header.csb_id = load_be32(message.data() + 4);
    parsed.header.cs_count = message[8];
    parsed.header.cs_id_map_type = message[9];

    if (parsed.header.version != kMikeyVersion) {
        return fail(ErrorCode::UnsupportedVersion, 0,
                    "only MIKEY version 1 is accepted");
    }
    if (parsed.header.data_type != kDataTypeInitiator &&
        parsed.header.data_type != kDataTypeVerification) {
        return fail(ErrorCode::UnsupportedDataType, 1,
                    "only PSK initiator/verification messages are accepted");
    }
    if (parsed.header.cs_count == 0) {
        return fail(ErrorCode::InvalidCommonHeader, 8,
                    "#CS must be at least one");
    }
    if (parsed.header.cs_id_map_type != 0) {
        return fail(ErrorCode::UnsupportedCsIdMap, 9,
                    "only the SRTP CS ID map is supported");
    }

    const std::size_t map_bytes =
        static_cast<std::size_t>(parsed.header.cs_count) * 4;
    if (message.size() < 10 + map_bytes) {
        return fail(ErrorCode::Truncated, 10,
                    "truncated SRTP CS ID map");
    }
    parsed.header.cs_ids.reserve(parsed.header.cs_count);
    for (std::size_t i = 0; i < parsed.header.cs_count; ++i) {
        parsed.header.cs_ids.push_back(
            CsId{load_be32(message.data() + 10 + i * 4)});
    }

    std::size_t cursor = 10 + map_bytes;
    std::uint8_t expected_type = parsed.header.next_payload;
    std::size_t payload_count = 0;
    bool saw_timestamp = false;
    bool saw_rand = false;
    bool saw_kemac = false;
    bool saw_verification = false;
    std::set<std::uint8_t> policy_numbers;

    while (expected_type != static_cast<std::uint8_t>(PayloadType::Last)) {
        if (payload_count++ >= limits.max_payloads) {
            return fail(ErrorCode::PayloadChainTruncated, cursor,
                        "too many payloads in Next Payload chain");
        }
        if (message.size() - cursor < 4) {
            return fail(ErrorCode::PayloadChainTruncated, cursor,
                        "Next Payload chain points past the message");
        }

        const std::uint8_t next = message[cursor];
        const std::uint8_t type = message[cursor + 1];
        const std::uint16_t length = load_be16(message.data() + cursor + 2);
        if (type != expected_type) {
            return fail(ErrorCode::PayloadChainMismatch, cursor,
                        "next-payload field does not match the payload type");
        }
        if (length < 4) {
            return fail(ErrorCode::InvalidPayloadLength, cursor,
                        "payload length is smaller than its header");
        }
        if (length > message.size() - cursor) {
            return fail(ErrorCode::PayloadChainTruncated, cursor,
                        "payload length exceeds the remaining message");
        }

        ByteView body(message.data() + cursor + 4, length - 4);
        switch (static_cast<PayloadType>(type)) {
            case PayloadType::Timestamp: {
                if (saw_timestamp) {
                    return fail(ErrorCode::DuplicatePayload, cursor,
                                "duplicate Timestamp payload");
                }
                saw_timestamp = true;
                if (body.size() < 1) {
                    return fail(ErrorCode::InvalidTimestamp, cursor,
                                "Timestamp payload has no TS type");
                }
                TimestampPayload timestamp;
                timestamp.type =
                    static_cast<TimestampType>(body[0]);
                timestamp.offset = cursor + 4;
                if (timestamp.type == TimestampType::Counter) {
                    if (body.size() != 5) {
                        return fail(ErrorCode::InvalidTimestamp, cursor,
                                    "COUNTER Timestamp must be 32 bits");
                    }
                    timestamp.value = load_be32(body.data() + 1);
                } else if (timestamp.type == TimestampType::NtpUtc ||
                           timestamp.type == TimestampType::Ntp) {
                    if (body.size() != 9) {
                        return fail(ErrorCode::InvalidTimestamp, cursor,
                                    "NTP Timestamp must be 64 bits");
                    }
                    timestamp.value = load_be64(body.data() + 1);
                } else {
                    return fail(ErrorCode::InvalidTimestamp, cursor,
                                "unsupported Timestamp type");
                }
                parsed.timestamp = timestamp;
                break;
            }
            case PayloadType::Rand: {
                if (saw_rand) {
                    return fail(ErrorCode::DuplicatePayload, cursor,
                                "duplicate RAND payload");
                }
                saw_rand = true;
                if (body.size() < 16 ||
                    body.size() > limits.max_rand_bytes) {
                    return fail(ErrorCode::InvalidRand, cursor,
                                "RAND must be 16..max_rand_bytes bytes");
                }
                parsed.rand = RandPayload{body.to_bytes(), cursor};
                break;
            }
            case PayloadType::Id: {
                if (body.size() < 2) {
                    return fail(ErrorCode::InvalidIdentity, cursor,
                                "truncated ID payload");
                }
                const std::uint8_t id_length = body[1];
                if (id_length == 0 ||
                    id_length > limits.max_identity_bytes ||
                    body.size() != 2 + static_cast<std::size_t>(id_length)) {
                    return fail(ErrorCode::InvalidIdentity, cursor,
                                "ID length does not match the payload");
                }
                if (parsed.ids.size() >= limits.max_identities) {
                    return fail(ErrorCode::InvalidIdentity, cursor,
                                "too many ID payloads");
                }
                IdPayload id;
                id.id_type = body[0];
                id.value.assign(body.data() + 2, body.data() + body.size());
                id.offset = cursor;
                parsed.ids.push_back(std::move(id));
                break;
            }
            case PayloadType::SecurityPolicy: {
                if (body.size() < 4) {
                    return fail(ErrorCode::InvalidSecurityPolicy, cursor,
                                "truncated Security Policy header");
                }
                SecurityPolicy policy;
                policy.policy_no = body[0];
                policy.protocol_type = body[1];
                const std::uint16_t param_length =
                    load_be16(body.data() + 2);
                if (body.size() != 4 + static_cast<std::size_t>(param_length)) {
                    return fail(ErrorCode::InvalidSecurityPolicy, cursor,
                                "SP policy-parameter length mismatch");
                }
                if (!policy_numbers.insert(policy.policy_no).second) {
                    return fail(ErrorCode::DuplicatePayload, cursor,
                                "duplicate security policy number");
                }
                std::size_t param_cursor = 4;
                std::set<std::uint8_t> param_types;
                while (param_cursor < body.size()) {
                    if (body.size() - param_cursor < 2) {
                        return fail(ErrorCode::InvalidSecurityPolicy, cursor,
                                    "truncated SP policy parameter");
                    }
                    const std::uint8_t param_type = body[param_cursor];
                    const std::uint8_t value_length = body[param_cursor + 1];
                    const std::size_t value_offset = param_cursor + 2;
                    if (value_length == 0 ||
                        value_length > body.size() - value_offset) {
                        return fail(ErrorCode::InvalidSecurityPolicy, cursor,
                                    "invalid SP policy parameter length");
                    }
                    if (!param_types.insert(param_type).second) {
                        return fail(ErrorCode::InvalidSecurityPolicy, cursor,
                                    "duplicate SP policy parameter type");
                    }
                    if (policy.params.size() >= limits.max_policy_params) {
                        return fail(ErrorCode::InvalidSecurityPolicy, cursor,
                                    "too many SP policy parameters");
                    }
                    SpParam param;
                    param.type = param_type;
                    param.value.assign(
                        body.data() + value_offset,
                        body.data() + value_offset + value_length);
                    policy.params.push_back(std::move(param));
                    param_cursor = value_offset + value_length;
                }
                policy.offset = cursor;
                parsed.security_policies.push_back(std::move(policy));
                break;
            }
            case PayloadType::Kemac: {
                if (saw_kemac) {
                    return fail(ErrorCode::DuplicatePayload, cursor,
                                "duplicate KEMAC payload");
                }
                saw_kemac = true;
                if (body.size() < 6) {
                    return fail(ErrorCode::Truncated, cursor,
                                "truncated KEMAC payload");
                }
                KemacPayload kemac;
                kemac.offset = cursor;
                kemac.encr_alg = body[0];
                const std::uint16_t encr_length =
                    load_be16(body.data() + 1);
                std::size_t body_cursor = 3;
                if (encr_length > body.size() - body_cursor) {
                    return fail(ErrorCode::InvalidPayloadLength, cursor,
                                "KEMAC encrypted-data length is out of bounds");
                }
                kemac.encrypted_key_data.assign(
                    body.data() + body_cursor,
                    body.data() + body_cursor + encr_length);
                body_cursor += encr_length;
                if (body.size() - body_cursor < 3) {
                    return fail(ErrorCode::Truncated, cursor,
                                "truncated KEMAC MAC header");
                }
                kemac.mac_alg = body[body_cursor];
                const std::uint16_t mac_length =
                    load_be16(body.data() + body_cursor + 1);
                body_cursor += 3;
                if (mac_length > body.size() - body_cursor) {
                    return fail(ErrorCode::InvalidPayloadLength, cursor,
                                "KEMAC MAC length is out of bounds");
                }
                if (body_cursor + mac_length != body.size()) {
                    return fail(ErrorCode::InvalidPayloadLength, cursor,
                                "unexpected bytes after the KEMAC MAC");
                }
                kemac.mac.assign(body.data() + body_cursor,
                                 body.data() + body_cursor + mac_length);
                kemac.mac_offset = cursor + 4 + body_cursor;
                if (kemac.encr_alg == 0) {
                    return fail(ErrorCode::NullEncryption, cursor,
                                "KEMAC NULL encryption is forbidden");
                }
                if (kemac.mac_alg == 0) {
                    return fail(ErrorCode::NullMac, cursor,
                                "KEMAC NULL authentication is forbidden");
                }
                parsed.kemac = std::move(kemac);
                if (next != static_cast<std::uint8_t>(PayloadType::Last) ||
                    cursor + length != message.size()) {
                    return fail(ErrorCode::PayloadOrder, cursor,
                                "KEMAC must be the final payload");
                }
                break;
            }
            case PayloadType::Verification: {
                if (saw_verification) {
                    return fail(ErrorCode::DuplicatePayload, cursor,
                                "duplicate Verification payload");
                }
                saw_verification = true;
                if (body.size() != 1 + kSha256Length) {
                    return fail(ErrorCode::InvalidMacLength, cursor,
                                "Verification payload must carry a 32-byte MAC");
                }
                VerificationPayload verification;
                verification.auth_alg = body[0];
                verification.mac.assign(body.data() + 1, body.data() + body.size());
                verification.offset = cursor;
                verification.mac_offset = cursor + 5;
                parsed.verification = std::move(verification);
                if (next != static_cast<std::uint8_t>(PayloadType::Last) ||
                    cursor + length != message.size()) {
                    return fail(ErrorCode::PayloadOrder, cursor,
                                "Verification payload must be the final payload");
                }
                break;
            }
            case PayloadType::Last:
            case PayloadType::KeyData:
                return fail(ErrorCode::UnknownPayload, cursor,
                            "payload type is not valid at message level");
        }

        cursor += length;
        if (next == static_cast<std::uint8_t>(PayloadType::Last)) {
            if (cursor != message.size()) {
                return fail(ErrorCode::TrailingData, cursor,
                            "bytes remain after the final payload");
            }
            expected_type = next;
        } else {
            expected_type = next;
        }
    }

    if (cursor != message.size()) {
        return fail(ErrorCode::TrailingData, cursor,
                    "payload chain does not cover the entire message");
    }

    if (parsed.header.data_type == kDataTypeInitiator) {
        if (!parsed.timestamp || !parsed.rand || !parsed.kemac) {
            return fail(ErrorCode::MissingPayload, cursor,
                        "I_MESSAGE requires T, RAND, and KEMAC");
        }
        if (parsed.security_policies.empty()) {
            return fail(ErrorCode::MissingPayload, cursor,
                        "I_MESSAGE requires an SP payload");
        }
        if (parsed.verification) {
            return fail(ErrorCode::PayloadOrder, cursor,
                        "V payload is not allowed in I_MESSAGE");
        }
    } else {
        if (!parsed.timestamp || !parsed.verification) {
            return fail(ErrorCode::MissingPayload, cursor,
                        "V_MESSAGE requires T and V payloads");
        }
        if (parsed.kemac || parsed.rand || !parsed.security_policies.empty()) {
            return fail(ErrorCode::PayloadOrder, cursor,
                        "PSK V_MESSAGE contains an unexpected payload");
        }
    }
    return parsed;
}

Result<DerivedKeys> derive_kemac_keys(ByteView psk, std::uint32_t csb_id,
                                      ByteView rand,
                                      const KeyLengths& lengths,
                                      DerivationMode mode,
                                      const CryptoCallbacks& crypto) {
    if (mode == DerivationMode::Auto) {
        mode = DerivationMode::Rfc3830Constants;
    }
    return derive_one(psk, csb_id, rand, lengths, mode, crypto);
}

Bytes verification_mac_input(ByteView responder_prefix_without_mac,
                             ByteView initiator_id,
                             ByteView responder_id,
                             const TimestampPayload& initiator_timestamp) {
    Bytes input;
    input.reserve(responder_prefix_without_mac.size() + initiator_id.size() +
                  responder_id.size() + 9);
    input.insert(input.end(), responder_prefix_without_mac.begin(),
                 responder_prefix_without_mac.end());
    input.insert(input.end(), initiator_id.begin(), initiator_id.end());
    input.insert(input.end(), responder_id.begin(), responder_id.end());
    const Bytes timestamp = timestamp_value_bytes(initiator_timestamp);
    input.insert(input.end(), timestamp.begin(), timestamp.end());
    return input;
}

CryptoCallbacks::CryptoCallbacks()
    : hmac_sha256([](ByteView key, ByteView data) {
          return crypto::hmac_sha256(key, data);
      }),
      aes_ctr([](ByteView key, ByteView iv, ByteView input) {
          return crypto::aes_128_ctr(key, iv, input);
      }) {}

CryptoCallbacks::CryptoCallbacks(HmacSha256Fn hmac, AesCtrFn aes)
    : hmac_sha256(std::move(hmac)), aes_ctr(std::move(aes)) {}

CryptoCallbacks CryptoCallbacks::secure_defaults() {
    return CryptoCallbacks{};
}

struct SessionVerifier::Impl {
    struct Pending {
        Bytes initiator_id;
        Bytes responder_id;
        TimestampPayload timestamp;
        DerivedKeys keys;
        ParsedMessage message;
    };

    struct Entry {
        TimestampPayload last;
        std::optional<Pending> pending;
    };

    explicit Impl(VerifierConfig value) : config(std::move(value)) {}

    VerifierConfig config;
    std::map<SessionKey, Entry> sessions;
    std::mutex mutex;

    std::uint64_t now() const {
        if (config.unix_time_seconds) {
            try {
                return config.unix_time_seconds();
            } catch (...) {
                return 0;
            }
        }
        const std::time_t value = std::time(nullptr);
        return value < 0 ? 0 : static_cast<std::uint64_t>(value);
    }

    void prune(std::uint64_t now_unix) {
        const std::int64_t now_ntp =
            static_cast<std::int64_t>(now_unix) +
            static_cast<std::int64_t>(kNtpUnixEpochOffset);
        const std::int64_t retention =
            static_cast<std::int64_t>(config.clock_skew.count()) +
            static_cast<std::int64_t>(config.replay_retention.count());
        for (auto it = sessions.begin(); it != sessions.end();) {
            if (it->second.last.is_ntp() &&
                static_cast<std::int64_t>(it->second.last.ntp_seconds()) <
                    now_ntp - retention) {
                it = sessions.erase(it);
            } else {
                ++it;
            }
        }
    }

    Status commit_replay(const SessionKey& key,
                         const TimestampPayload& timestamp,
                         std::optional<Pending> pending,
                         std::uint64_t now_unix) {
        auto it = sessions.find(key);
        if (it == sessions.end()) {
            if (sessions.size() >= config.max_replay_sessions) {
                prune(now_unix);
            }
            if (sessions.size() >= config.max_replay_sessions) {
                return fail(ErrorCode::ReplayCacheFull, timestamp.offset,
                            "replay cache is full of active sessions");
            }
            Entry entry;
            entry.last = timestamp;
            entry.pending = std::move(pending);
            sessions.emplace(key, std::move(entry));
            return Status::success();
        }

        if (it->second.last.type != timestamp.type) {
            return fail(ErrorCode::ReplayTypeChanged, timestamp.offset,
                        "timestamp type changed within a session");
        }
        if (timestamp.value <= it->second.last.value) {
            return fail(ErrorCode::ReplayDetected, timestamp.offset,
                        "timestamp is not strictly increasing");
        }
        it->second.last = timestamp;
        it->second.pending = std::move(pending);
        return Status::success();
    }

    Result<DerivedKeys> authenticate_kemac(
        const ParsedMessage& message) const {
        const auto& kemac = *message.kemac;
        if (kemac.encr_alg == 0) {
            return fail(ErrorCode::NullEncryption, kemac.offset,
                        "KEMAC NULL encryption is forbidden");
        }
        if (kemac.encr_alg != 1) {
            return fail(ErrorCode::UnsupportedEncryption, kemac.offset,
                        "only AES-CM-128 KEMAC encryption is supported");
        }
        if (kemac.mac_alg == 0) {
            return fail(ErrorCode::NullMac, kemac.offset,
                        "KEMAC NULL authentication is forbidden");
        }
        if (kemac.mac_alg != 2) {
            return fail(ErrorCode::UnsupportedMac, kemac.offset,
                        "only HMAC-SHA-256-256 KEMAC authentication is supported");
        }
        if (kemac.mac.size() != kSha256Length) {
            return fail(ErrorCode::InvalidMacLength, kemac.offset,
                        "HMAC-SHA-256 must be 32 bytes");
        }

        std::vector<DerivationMode> modes;
        if (config.derivation_mode == DerivationMode::Auto) {
            modes = {DerivationMode::Rfc3830Constants,
                     DerivationMode::Rfc3830TgkConstants,
                     DerivationMode::NamedLabels};
        } else {
            modes = {config.derivation_mode};
        }

        ByteView mac_input(message.raw.data(), kemac.mac_offset);
        for (DerivationMode mode : modes) {
            auto keys = derive_kemac_keys(
                config.psk, message.header.csb_id, message.rand->value,
                config.key_lengths, mode, config.crypto);
            if (!keys) {
                return keys.status;
            }
            auto tag = invoke_hmac(config.crypto, keys->auth_key,
                                   mac_input, kemac.offset);
            if (!tag) {
                return tag.status;
            }
            if (constant_time_equal(*tag, kemac.mac)) {
                return keys;
            }
        }
        return fail(ErrorCode::MacVerificationFailed, kemac.mac_offset,
                    "KEMAC MAC verification failed");
    }

    Result<std::vector<Bytes>> decrypt_kemac_candidates(
        const ParsedMessage& message, const DerivedKeys& keys) const {
        const auto ivs = make_aes_iv_candidates(
            keys.salt_key, keys.mode, message.header.csb_id,
            *message.timestamp);
        std::vector<Bytes> plaintexts;
        plaintexts.reserve(ivs.size());
        for (const Bytes& iv : ivs) {
            auto plaintext = invoke_aes_ctr(
                config.crypto, keys.encr_key, iv,
                message.kemac->encrypted_key_data, message.kemac->offset);
            if (!plaintext) {
                return plaintext.status;
            }
            plaintexts.push_back(std::move(*plaintext));
        }
        return plaintexts;
    }

    Result<VerifiedInitiator> accept_initiator(ByteView wire) {
        auto parsed = parse_message(wire, config.limits);
        if (!parsed) {
            return parsed.status;
        }
        ParsedMessage& message = *parsed;
        if (message.header.data_type != kDataTypeInitiator) {
            return fail(ErrorCode::UnsupportedDataType, 1,
                        "expected I_MESSAGE");
        }
        if (message.header.prf_func != 1) {
            return fail(ErrorCode::UnsupportedPrf, 3,
                        "PRF func must be PRF-HMAC-SHA-256 (1)");
        }
        const IdPayload* initiator = message.initiator_identity();
        const IdPayload* responder = message.responder_identity();
        if (initiator == nullptr) {
            return fail(ErrorCode::MissingInitiatorId, 0,
                        "I_MESSAGE must identify the initiator");
        }
        if (responder == nullptr) {
            return fail(ErrorCode::MissingResponderId, 0,
                        "I_MESSAGE must identify the responder");
        }

        const std::uint64_t now_unix = now();
        auto timestamp_status =
            validate_timestamp(*message.timestamp, now_unix,
                               config.clock_skew);
        if (!timestamp_status) {
            return timestamp_status;
        }

        auto keys = authenticate_kemac(message);
        if (!keys) {
            return keys.status;
        }
        auto plaintexts = decrypt_kemac_candidates(message, *keys);
        if (!plaintexts) {
            return plaintexts.status;
        }
        std::optional<std::vector<KeyData>> key_data;
        Status key_data_error =
            fail(ErrorCode::DecryptionFailed, message.kemac->offset,
                 "decrypted Key Data did not validate");
        const auto error_priority = [](ErrorCode code) {
            switch (code) {
                case ErrorCode::InvalidKeyValidity:
                case ErrorCode::KeyNotYetValid:
                case ErrorCode::KeyExpired:
                case ErrorCode::InvalidKeyLength:
                    return 2;
                case ErrorCode::InvalidKeyData:
                case ErrorCode::UnsupportedKeyType:
                case ErrorCode::UnsupportedKeyValidity:
                    return 1;
                default:
                    return 0;
            }
        };
        Bytes selected_plaintext;
        for (Bytes& plaintext : *plaintexts) {
            auto parsed_keys = parse_key_data(
                plaintext, config.limits, config, now_unix);
            if (parsed_keys) {
                key_data = std::move(*parsed_keys);
                selected_plaintext = std::move(plaintext);
                break;
            }
            if (error_priority(parsed_keys.status.code) >
                error_priority(key_data_error.code)) {
                key_data_error = parsed_keys.status;
            }
        }
        if (!key_data) {
            return key_data_error;
        }
        auto policy_status = validate_security_policies(config, message);
        if (!policy_status) {
            return policy_status;
        }

        Pending pending;
        pending.initiator_id = initiator->value;
        pending.responder_id = responder->value;
        pending.timestamp = *message.timestamp;
        pending.keys = *keys;
        pending.message = message;

        const SessionKey session_key{
            bytes_as_key(initiator->value), message.header.csb_id};
        std::optional<Pending> stored_pending;
        if (message.header.verification_requested) {
            stored_pending = std::move(pending);
        }
        auto commit = commit_replay(session_key, *message.timestamp,
                                    std::move(stored_pending), now_unix);
        if (!commit) {
            return commit;
        }

        VerifiedInitiator verified;
        verified.message = std::move(message);
        verified.transport_keys = std::move(*keys);
        verified.key_data = std::move(*key_data);
        verified.decrypted_key_data = std::move(selected_plaintext);
        return verified;
    }

    Result<VerifiedResponder> accept_verification(ByteView wire) {
        auto parsed = parse_message(wire, config.limits);
        if (!parsed) {
            return parsed.status;
        }
        ParsedMessage& message = *parsed;
        if (message.header.data_type != kDataTypeVerification) {
            return fail(ErrorCode::UnsupportedDataType, 1,
                        "expected V_MESSAGE");
        }
        if (message.header.prf_func != 1) {
            return fail(ErrorCode::UnsupportedPrf, 3,
                        "PRF func must be PRF-HMAC-SHA-256 (1)");
        }
        if (!message.verification) {
            return fail(ErrorCode::MissingPayload, 0,
                        "V_MESSAGE has no Verification payload");
        }
        if (message.verification->auth_alg == 0) {
            return fail(ErrorCode::NullMac, message.verification->offset,
                        "Verification NULL authentication is forbidden");
        }
        if (message.verification->auth_alg != 2) {
            return fail(ErrorCode::UnsupportedMac,
                        message.verification->offset,
                        "Verification must use HMAC-SHA-256-256");
        }
        if (message.ids.empty()) {
            return fail(ErrorCode::MissingInitiatorId, 0,
                        "V_MESSAGE must identify the initiator");
        }

        std::vector<std::string> identity_candidates;
        identity_candidates.push_back(
            bytes_as_key(message.ids.back().value));
        if (message.ids.size() >= 2) {
            identity_candidates.push_back(
                bytes_as_key(message.ids.front().value));
        }
        auto it = sessions.end();
        for (const auto& candidate : identity_candidates) {
            SessionKey session_key{candidate, message.header.csb_id};
            auto found = sessions.find(session_key);
            if (found != sessions.end()) {
                it = found;
                break;
            }
        }
        if (it == sessions.end() || !it->second.pending) {
            return fail(ErrorCode::NoVerificationState, 0,
                        "no pending I_MESSAGE for this (InitiatorID, CSB ID)");
        }
        const Pending& pending = *it->second.pending;
        if (!pending.message.header.verification_requested) {
            return fail(ErrorCode::VerificationNotRequested, 0,
                        "the initiator did not request a V_MESSAGE");
        }
        if (message.ids.size() > 2) {
            return fail(ErrorCode::CrossSessionMismatch, 0,
                        "V_MESSAGE contains unexpected identity payloads");
        }
        const IdPayload* initiator = nullptr;
        const IdPayload* responder = nullptr;
        for (const auto& identity : message.ids) {
            if (constant_time_equal(identity.value, pending.initiator_id)) {
                initiator = &identity;
            } else if (constant_time_equal(identity.value,
                                           pending.responder_id)) {
                responder = &identity;
            } else {
                return fail(ErrorCode::CrossSessionMismatch, 0,
                            "V_MESSAGE contains an unknown identity");
            }
        }
        if (initiator == nullptr) {
            return fail(ErrorCode::CrossSessionMismatch, 0,
                        "V_MESSAGE initiator identity does not match");
        }

        if (message.timestamp->type != pending.timestamp.type ||
            message.timestamp->value != pending.timestamp.value) {
            return fail(ErrorCode::CrossSessionMismatch,
                        message.timestamp->offset,
                        "V_MESSAGE timestamp does not match the I_MESSAGE");
        }
        if (message.header.prf_func != pending.message.header.prf_func ||
            message.header.cs_count != pending.message.header.cs_count ||
            message.header.cs_id_map_type !=
                pending.message.header.cs_id_map_type) {
            return fail(ErrorCode::CrossSessionMismatch, 0,
                        "V_MESSAGE common-header parameters do not match");
        }
        if (message.header.cs_ids.size() !=
            pending.message.header.cs_ids.size()) {
            return fail(ErrorCode::CrossSessionMismatch, 0,
                        "V_MESSAGE CS ID map does not match");
        }
        for (std::size_t i = 0; i < message.header.cs_ids.size(); ++i) {
            if (message.header.cs_ids[i].ssrc !=
                pending.message.header.cs_ids[i].ssrc) {
                return fail(ErrorCode::CrossSessionMismatch, 0,
                            "V_MESSAGE CS ID map does not match");
            }
        }

        (void)responder;

        const std::size_t mac_offset = message.verification->mac_offset;
        ByteView prefix(message.raw.data(), mac_offset);
        const Bytes primary = verification_mac_input(
            prefix, pending.initiator_id, pending.responder_id,
            pending.timestamp);

        std::vector<Bytes> candidates;
        candidates.push_back(primary);
        Bytes typed_primary(prefix.begin(), prefix.end());
        typed_primary.insert(typed_primary.end(), pending.initiator_id.begin(),
                             pending.initiator_id.end());
        typed_primary.insert(typed_primary.end(), pending.responder_id.begin(),
                             pending.responder_id.end());
        const Bytes typed_timestamp =
            typed_timestamp_value_bytes(pending.timestamp);
        typed_primary.insert(typed_primary.end(), typed_timestamp.begin(),
                             typed_timestamp.end());
        candidates.push_back(std::move(typed_primary));
        candidates.push_back(pending.message.raw);
        Bytes prefix_and_original(prefix.begin(), prefix.end());
        prefix_and_original.insert(prefix_and_original.end(),
                                   pending.message.raw.begin(),
                                   pending.message.raw.end());
        candidates.push_back(std::move(prefix_and_original));

        bool verified = false;
        for (const Bytes& candidate : candidates) {
            auto tag = invoke_hmac(config.crypto, pending.keys.auth_key,
                                   candidate, mac_offset);
            if (!tag) {
                return tag.status;
            }
            if (constant_time_equal(*tag, message.verification->mac)) {
                verified = true;
                break;
            }
        }
        if (!verified) {
            return fail(ErrorCode::VerificationFailed, mac_offset,
                        "V payload MAC verification failed");
        }

        VerifiedResponder result;
        result.csb_id = message.header.csb_id;
        result.initiator_timestamp = pending.timestamp;
        result.message = std::move(message);
        it->second.pending.reset();
        return result;
    }
};

SessionVerifier::SessionVerifier(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

SessionVerifier::~SessionVerifier() = default;
SessionVerifier::SessionVerifier(SessionVerifier&&) noexcept = default;
SessionVerifier& SessionVerifier::operator=(SessionVerifier&&) noexcept =
    default;

Result<SessionVerifier> SessionVerifier::create(VerifierConfig config) {
    if (config.psk.empty()) {
        return fail(ErrorCode::InvalidArgument, 0,
                    "pre-shared key must not be empty");
    }
    if (!config.crypto.hmac_sha256 || !config.crypto.aes_ctr) {
        return fail(ErrorCode::InvalidArgument, 0,
                    "both crypto callbacks must be configured");
    }
    if (config.max_replay_sessions == 0) {
        return fail(ErrorCode::InvalidArgument, 0,
                    "max_replay_sessions must be positive");
    }
    if (config.clock_skew.count() < 0 ||
        config.replay_retention.count() < 0) {
        return fail(ErrorCode::InvalidArgument, 0,
                    "time windows must not be negative");
    }
    if (config.key_lengths.encr_key != 16 ||
        config.key_lengths.auth_key != kSha256Length ||
        config.key_lengths.salt_key != 14) {
        return fail(ErrorCode::InvalidArgument, 0,
                    "AES-CM-128/HMAC-SHA-256/SRTP requires key lengths "
                    "16/32/14 bytes");
    }
    return SessionVerifier(std::make_unique<Impl>(std::move(config)));
}

Result<VerifiedInitiator> SessionVerifier::accept_initiator(ByteView message) {
    if (!impl_) {
        return fail(ErrorCode::InvalidArgument, 0,
                    "SessionVerifier has been moved from");
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->accept_initiator(message);
}

Result<VerifiedResponder> SessionVerifier::accept_verification(
    ByteView message) {
    if (!impl_) {
        return fail(ErrorCode::InvalidArgument, 0,
                    "SessionVerifier has been moved from");
    }
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->accept_verification(message);
}

}  // namespace mikey
