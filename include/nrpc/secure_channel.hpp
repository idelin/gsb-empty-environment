#ifndef NRPC_SECURE_CHANNEL_HPP
#define NRPC_SECURE_CHANNEL_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace nrpc {

inline constexpr std::size_t kChallengeSize = 8;
inline constexpr std::size_t kCredentialSize = 8;
inline constexpr std::size_t kSessionKeySize = 16;
inline constexpr std::size_t kAuthenticatorWireSize = 12;
inline constexpr std::size_t kTimestampSize = 4;

using Challenge = std::array<std::uint8_t, kChallengeSize>;
using Credential = std::array<std::uint8_t, kCredentialSize>;
using SessionKey = std::array<std::uint8_t, kSessionKeySize>;
using AuthenticatorWire = std::array<std::uint8_t, kAuthenticatorWireSize>;

struct Authenticator {
    Credential credential{};
    std::uint32_t timestamp = 0;
};

enum class Status : int {
    Ok = 0,
    InvalidArgument,
    WeakChallenge,
    UnsupportedNegotiation,
    CryptoCallbackMissing,
    CryptoCallbackFailed,
    CredentialMismatch,
    TimestampOutsideWindow,
    TimestampReplayed,
    ChannelNotFound,
    InternalError
};

const char* status_message(Status status);

std::uint16_t read_le16(const std::uint8_t* data);
std::uint32_t read_le32(const std::uint8_t* data);
std::uint64_t read_le64(const std::uint8_t* data);
void write_le16(std::uint8_t* data, std::uint16_t value);
void write_le32(std::uint8_t* data, std::uint32_t value);
void write_le64(std::uint8_t* data, std::uint64_t value);

Challenge decode_challenge(const std::uint8_t data[kChallengeSize]);
void encode_challenge(const Challenge& challenge, std::uint8_t data[kChallengeSize]);
std::uint32_t decode_negotiate_flags(const std::uint8_t data[kTimestampSize]);
void encode_negotiate_flags(std::uint32_t flags, std::uint8_t data[kTimestampSize]);

Authenticator decode_authenticator(const AuthenticatorWire& wire);
AuthenticatorWire encode_authenticator(const Authenticator& authenticator);

inline bool constant_time_equal(const std::uint8_t* left,
                                const std::uint8_t* right,
                                std::size_t length) noexcept {
    std::uint8_t difference = 0;
    for (std::size_t index = 0; index < length; ++index) {
        difference = static_cast<std::uint8_t>(difference | (left[index] ^ right[index]));
    }
    return difference == 0;
}

template <std::size_t Size>
bool constant_time_equal(const std::array<std::uint8_t, Size>& left,
                        const std::array<std::uint8_t, Size>& right) noexcept {
    return constant_time_equal(left.data(), right.data(), Size);
}

Credential add_timestamp_to_credential(const Credential& credential,
                                       std::uint32_t timestamp) noexcept;

namespace negotiate_flags {

inline constexpr std::uint32_t kStrongKey = 0x00004000u;
inline constexpr std::uint32_t kPasswordSet2 = 0x00020000u;
inline constexpr std::uint32_t kGetDomainInfo = 0x00040000u;
inline constexpr std::uint32_t kCrossForestTrusts = 0x00080000u;
inline constexpr std::uint32_t kNeutralizeNt4Emulation = 0x00100000u;
inline constexpr std::uint32_t kRodcPassThrough = 0x00200000u;
inline constexpr std::uint32_t kAesSha2 = 0x01000000u;
inline constexpr std::uint32_t kAuthenticatedRpcLsass = 0x20000000u;
inline constexpr std::uint32_t kSecureRpc = 0x40000000u;
inline constexpr std::uint32_t kKerberos = 0x80000000u;

inline constexpr std::uint32_t kSupportsStrongKey = kStrongKey;
inline constexpr std::uint32_t kSupportsAes = kAesSha2;
inline constexpr std::uint32_t kSupportsSecureRpc = kSecureRpc;

inline constexpr std::uint32_t kHardenedRequired =
    kAesSha2 | kStrongKey | kSecureRpc;

}  // namespace negotiate_flags

struct CryptoCallbacks {
    using HmacSha256Function = std::function<bool(
        const std::uint8_t* key,
        std::size_t key_length,
        const std::uint8_t* message,
        std::size_t message_length,
        std::uint8_t* digest)>;

    using Aes128Cfb8EncryptFunction = std::function<bool(
        const SessionKey& key,
        const std::array<std::uint8_t, kSessionKeySize>& iv,
        const std::uint8_t* input,
        std::size_t input_length,
        std::uint8_t* output)>;

    HmacSha256Function hmac_sha256;
    Aes128Cfb8EncryptFunction aes128_cfb8_encrypt;
};

struct ChallengePolicy {
    bool reject_all_zero = true;
    std::size_t minimum_distinct_bytes = 4;
    std::size_t minimum_first_five_distinct = 2;
};

struct NegotiationPolicy {
    std::uint32_t required_flags = negotiate_flags::kHardenedRequired;
    bool reject_weak_algorithm_fallback = true;
};

struct TimestampPolicy {
    std::uint32_t clock_skew_seconds = 300;
    bool enforce_strict_monotonic = true;
    bool accept_wraparound_advance = true;
};

struct SecurityPolicy {
    ChallengePolicy challenge;
    NegotiationPolicy negotiation;
    TimestampPolicy timestamp;
};

struct ChannelKey {
    std::string computer_name;
    std::uint64_t channel_id = 0;

    bool operator==(const ChannelKey& other) const {
        return channel_id == other.channel_id && computer_name == other.computer_name;
    }
};

struct ChannelKeyHash {
    std::size_t operator()(const ChannelKey& key) const noexcept {
        std::size_t hash = std::hash<std::string>{}(key.computer_name);
        const std::size_t channel_hash = std::hash<std::uint64_t>{}(key.channel_id);
        hash ^= channel_hash + 0x9e3779b97f4a7c15ULL + (hash << 6) + (hash >> 2);
        return hash;
    }
};

struct HandshakeRequest {
    ChannelKey channel;
    Challenge client_challenge{};
    Challenge server_challenge{};
    std::uint32_t negotiate_flags = 0;
    SessionKey machine_nt_hash{};
    Credential client_credential{};
};

struct HandshakeOutcome {
    Status status = Status::InvalidArgument;
    SessionKey session_key{};
    Credential server_credential{};
    std::uint32_t negotiated_flags = 0;
};

struct AuthenticatorOutcome {
    Status status = Status::InvalidArgument;
    Authenticator server_authenticator{};
    std::uint64_t accepted_sequence = 0;
};

struct ChannelSnapshot {
    ChannelKey key;
    SessionKey session_key{};
    Credential client_stored_credential{};
    Credential server_stored_credential{};
    std::uint32_t last_timestamp = 0;
    bool has_timestamp = false;
    std::uint64_t accepted_authenticators = 0;
};

Status derive_aes_sha256_session_key(const CryptoCallbacks& crypto,
                                      const SessionKey& machine_nt_hash,
                                      const Challenge& client_challenge,
                                      const Challenge& server_challenge,
                                      SessionKey& session_key);

Status compute_netlogon_credential(const CryptoCallbacks& crypto,
                                   const SessionKey& session_key,
                                   const Credential& input,
                                   Credential& output);

Status validate_challenge(const Challenge& challenge, const ChallengePolicy& policy);

Status validate_negotiate_flags(std::uint32_t flags, const NegotiationPolicy& policy);

class SecureChannelAuthority {
public:
    SecureChannelAuthority(CryptoCallbacks crypto, SecurityPolicy policy = {});

    HandshakeOutcome complete_handshake(const HandshakeRequest& request);
    AuthenticatorOutcome verify_authenticator(const ChannelKey& key,
                                               const Authenticator& authenticator,
                                               std::uint32_t now_seconds);

    bool contains_channel(const ChannelKey& key) const;
    bool channel_snapshot(const ChannelKey& key, ChannelSnapshot& snapshot) const;
    std::size_t channel_count() const;
    bool erase_channel(const ChannelKey& key);

private:
    struct ChannelState {
        mutable std::mutex mutex;
        SessionKey session_key{};
        Credential client_stored_credential{};
        Credential server_stored_credential{};
        std::uint32_t last_timestamp = 0;
        bool has_timestamp = false;
        std::uint64_t accepted_authenticators = 0;
    };

    CryptoCallbacks crypto_;
    SecurityPolicy policy_;
    mutable std::mutex registry_mutex_;
    std::unordered_map<ChannelKey, std::shared_ptr<ChannelState>, ChannelKeyHash> channels_;
};

}  // namespace nrpc

#endif
