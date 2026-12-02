#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace mikey {

using Bytes = std::vector<std::uint8_t>;

class ByteView {
public:
    ByteView() = default;
    ByteView(const std::uint8_t* data, std::size_t size)
        : data_(data), size_(size) {}
    ByteView(const Bytes& bytes)
        : data_(bytes.data()), size_(bytes.size()) {}
    ByteView(const std::string& text)
        : data_(reinterpret_cast<const std::uint8_t*>(text.data())),
          size_(text.size()) {}
    ByteView(const char* text)
        : data_(reinterpret_cast<const std::uint8_t*>(text)),
          size_(text == nullptr ? 0 : std::strlen(text)) {}

    template <std::size_t N>
    ByteView(const std::array<std::uint8_t, N>& bytes)
        : data_(bytes.data()), size_(bytes.size()) {}

    const std::uint8_t* data() const noexcept { return data_; }
    std::size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }
    const std::uint8_t* begin() const noexcept { return data_; }
    const std::uint8_t* end() const noexcept { return data_ + size_; }
    std::uint8_t operator[](std::size_t index) const { return data_[index]; }

    Bytes to_bytes() const {
        if (size_ == 0) {
            return {};
        }
        return Bytes(data_, data_ + size_);
    }

private:
    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0;
};

enum class ErrorCode : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    MessageTooLarge,
    Truncated,
    UnsupportedVersion,
    UnsupportedDataType,
    InvalidCommonHeader,
    UnsupportedCsIdMap,
    PayloadChainTruncated,
    PayloadChainMismatch,
    InvalidPayloadLength,
    TrailingData,
    UnknownPayload,
    DuplicatePayload,
    MissingPayload,
    PayloadOrder,
    InvalidTimestamp,
    TimestampOutOfWindow,
    ReplayDetected,
    ReplayTypeChanged,
    ReplayCacheFull,
    MissingInitiatorId,
    MissingResponderId,
    InvalidIdentity,
    InvalidRand,
    InvalidSecurityPolicy,
    NullSecurityPolicyAlgorithm,
    SecurityPolicyMismatch,
    UnsupportedPrf,
    UnsupportedEncryption,
    NullEncryption,
    UnsupportedMac,
    NullMac,
    InvalidMacLength,
    MacVerificationFailed,
    CryptoCallbackFailed,
    DecryptionFailed,
    InvalidKeyData,
    UnsupportedKeyType,
    UnsupportedKeyValidity,
    InvalidKeyValidity,
    KeyNotYetValid,
    KeyExpired,
    InvalidKeyLength,
    NoVerificationState,
    VerificationNotRequested,
    CrossSessionMismatch,
    VerificationFailed
};

const char* error_code_name(ErrorCode code) noexcept;

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::size_t offset = 0;
    std::string detail;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static Status success() { return {}; }
};

template <typename T>
struct Result {
    std::optional<T> value;
    Status status;

    Result(T result) : value(std::move(result)) {}
    Result(Status error) : status(std::move(error)) {}

    bool ok() const noexcept { return value.has_value(); }
    explicit operator bool() const noexcept { return ok(); }

    T& operator*() { return *value; }
    const T& operator*() const { return *value; }
    T* operator->() { return &*value; }
    const T* operator->() const { return &*value; }
};

constexpr std::uint8_t kMikeyVersion = 1;
constexpr std::uint8_t kDataTypeInitiator = 0;
constexpr std::uint8_t kDataTypeVerification = 1;

enum class PayloadType : std::uint8_t {
    Last = 0,
    Kemac = 1,
    Timestamp = 5,
    Id = 6,
    Verification = 9,
    SecurityPolicy = 10,
    Rand = 11,
    KeyData = 20
};

enum class TimestampType : std::uint8_t {
    NtpUtc = 0,
    Ntp = 1,
    Counter = 2,
    NtpUtc32 = 3
};

enum class DerivationMode : std::uint8_t {
    Rfc3830Constants = 0,
    NamedLabels = 1,
    Auto = 2,
    Rfc3830TgkConstants = 3
};

struct CsId {
    std::uint32_t ssrc = 0;
};

struct CommonHeader {
    std::uint8_t version = 0;
    std::uint8_t data_type = 0;
    std::uint8_t next_payload = 0;
    bool verification_requested = false;
    std::uint8_t prf_func = 0;
    std::uint32_t csb_id = 0;
    std::uint8_t cs_count = 0;
    std::uint8_t cs_id_map_type = 0;
    std::vector<CsId> cs_ids;
};

struct TimestampPayload {
    TimestampType type = TimestampType::NtpUtc;
    std::uint64_t value = 0;
    std::size_t offset = 0;

    bool is_ntp() const noexcept {
        return type == TimestampType::NtpUtc || type == TimestampType::Ntp;
    }
    std::uint64_t ntp_seconds() const noexcept { return value >> 32; }
};

struct RandPayload {
    Bytes value;
    std::size_t offset = 0;
};

struct IdPayload {
    std::uint8_t id_type = 0;
    Bytes value;
    std::size_t offset = 0;
};

struct SpParam {
    std::uint8_t type = 0;
    Bytes value;
};

struct SecurityPolicy {
    std::uint8_t policy_no = 0;
    std::uint8_t protocol_type = 0;
    std::vector<SpParam> params;
    std::size_t offset = 0;

    const SpParam* find(std::uint8_t type) const noexcept;
};

struct KemacPayload {
    std::uint8_t encr_alg = 0;
    Bytes encrypted_key_data;
    std::uint8_t mac_alg = 0;
    Bytes mac;
    std::size_t offset = 0;
    std::size_t mac_offset = 0;
};

struct VerificationPayload {
    std::uint8_t auth_alg = 0;
    Bytes mac;
    std::size_t offset = 0;
    std::size_t mac_offset = 0;
};

struct ParsedMessage {
    CommonHeader header;
    std::optional<TimestampPayload> timestamp;
    std::optional<RandPayload> rand;
    std::vector<IdPayload> ids;
    std::vector<SecurityPolicy> security_policies;
    std::optional<KemacPayload> kemac;
    std::optional<VerificationPayload> verification;
    Bytes raw;

    const IdPayload* initiator_identity() const noexcept;
    const IdPayload* responder_identity() const noexcept;
};

struct ParseLimits {
    std::size_t max_message_size = 1024 * 1024;
    std::size_t max_payloads = 64;
    std::size_t max_rand_bytes = 128;
    std::size_t max_identities = 8;
    std::size_t max_identity_bytes = 1024;
    std::size_t max_policy_params = 64;
    std::size_t max_key_data_bytes = 64;
};

struct KeyLengths {
    std::size_t encr_key = 16;
    std::size_t auth_key = 32;
    std::size_t salt_key = 14;
};

struct DerivedKeys {
    Bytes encr_key;
    Bytes auth_key;
    Bytes salt_key;
    DerivationMode mode = DerivationMode::Rfc3830Constants;
};

using HmacSha256Fn =
    std::function<Bytes(ByteView key, ByteView data)>;
using AesCtrFn =
    std::function<Bytes(ByteView key, ByteView iv, ByteView input)>;

struct CryptoCallbacks {
    HmacSha256Fn hmac_sha256;
    AesCtrFn aes_ctr;

    CryptoCallbacks();
    CryptoCallbacks(HmacSha256Fn hmac, AesCtrFn aes);
    static CryptoCallbacks secure_defaults();
};

struct KeyData {
    std::uint8_t type = 0;
    std::uint8_t kv = 0;
    std::optional<std::uint32_t> spi;
    std::optional<std::uint32_t> valid_from;
    std::optional<std::uint32_t> valid_until;
    Bytes key;
};

struct VerifiedInitiator {
    ParsedMessage message;
    DerivedKeys transport_keys;
    std::vector<KeyData> key_data;
    Bytes decrypted_key_data;
};

struct VerifiedResponder {
    ParsedMessage message;
    std::uint32_t csb_id = 0;
    TimestampPayload initiator_timestamp;
};

struct VerifierConfig {
    Bytes psk;
    CryptoCallbacks crypto;
    ParseLimits limits;
    KeyLengths key_lengths;
    DerivationMode derivation_mode = DerivationMode::Auto;
    std::chrono::seconds clock_skew{300};
    std::function<std::uint64_t()> unix_time_seconds;
    std::size_t max_replay_sessions = 4096;
    std::chrono::seconds replay_retention{3600};
    bool validate_key_validity = true;
    bool reject_null_security_policy = true;
    std::uint8_t required_protocol_type = 0;
    std::function<Status(const SecurityPolicy&, const KemacPayload&)>
        policy_validator;
};

Result<ParsedMessage> parse_message(
    ByteView message, const ParseLimits& limits = {});

Result<DerivedKeys> derive_kemac_keys(
    ByteView psk, std::uint32_t csb_id, ByteView rand,
    const KeyLengths& lengths, DerivationMode mode,
    const CryptoCallbacks& crypto);

Bytes verification_mac_input(
    ByteView responder_prefix_without_mac,
    ByteView initiator_id,
    ByteView responder_id,
    const TimestampPayload& initiator_timestamp);

class SessionVerifier {
public:
    static Result<SessionVerifier> create(VerifierConfig config);
    ~SessionVerifier();

    SessionVerifier(SessionVerifier&&) noexcept;
    SessionVerifier& operator=(SessionVerifier&&) noexcept;
    SessionVerifier(const SessionVerifier&) = delete;
    SessionVerifier& operator=(const SessionVerifier&) = delete;

    Result<VerifiedInitiator> accept_initiator(ByteView message);
    Result<VerifiedResponder> accept_verification(ByteView message);

private:
    struct Impl;
    explicit SessionVerifier(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace mikey
