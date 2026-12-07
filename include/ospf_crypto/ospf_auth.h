#ifndef OSPF_CRYPTO_OSPF_AUTH_H
#define OSPF_CRYPTO_OSPF_AUTH_H

#include "ospf_crypto/hmac_sha256.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

namespace ospf {

constexpr std::size_t kOspfHeaderSize = 24;
constexpr std::size_t kSha256DigestSize = 32;
constexpr std::uint16_t kCryptographicAuthType = 2;
constexpr std::uint8_t kLlsOptionBit = 0x10;
constexpr std::uint32_t kApadWord = 0x878FE1F3u;

enum class PacketType : std::uint8_t {
    Hello = 1,
    DatabaseDescription = 2,
    LinkStateRequest = 3,
    LinkStateUpdate = 4,
    LinkStateAck = 5,
};

bool is_valid_packet_type(std::uint8_t type);

enum class AuthError {
    Ok = 0,
    NullArgument,
    TruncatedHeader,
    BadVersion,
    BadPacketType,
    BadPacketLength,
    AuthTypeNotCryptographic,
    AuthDataLengthInvalid,
    AuthTrailerSizeMismatch,
    LlsLengthInvalid,
    LlsBoundaryMismatch,
    LlsMalformed,
    UnknownKeyId,
    KeyNotYetValid,
    KeyExpired,
    NoUsableKey,
    DigestMismatch,
    SequenceRegression,
    RestartWindowExceeded,
};

const char* auth_error_message(AuthError error);

struct OspfHeader {
    std::uint8_t version{0};
    PacketType type{PacketType::Hello};
    std::uint16_t packet_length{0};
    std::uint32_t router_id{0};
    std::uint32_t area_id{0};
    std::uint16_t checksum{0};
    std::uint16_t auth_type{0};
    std::uint16_t reserved{0};
    std::uint8_t key_id{0};
    std::uint8_t auth_data_length{0};
    std::uint32_t sequence{0};
};

struct PacketLayout {
    OspfHeader header{};
    std::size_t ospf_bytes{0};
    bool has_lls{false};
    std::size_t lls_offset{0};
    std::size_t lls_bytes{0};
    std::size_t digest_offset{0};
    std::size_t total_bytes{0};
};

AuthError parse_packet(const std::uint8_t* data, std::size_t size, PacketLayout& layout);

std::array<std::uint8_t, kSha256DigestSize>
make_apad(std::optional<std::uint32_t> source_address = std::nullopt);

using TimePoint = std::chrono::system_clock::time_point;

struct AuthKey {
    std::uint8_t key_id{0};
    std::vector<std::uint8_t> secret;
    TimePoint valid_from{TimePoint::min()};
    TimePoint valid_until{TimePoint::max()};

    bool valid_at(TimePoint now) const
    {
        return now >= valid_from && now < valid_until;
    }
};

class KeyRing {
public:
    bool add(AuthKey key);
    bool add(std::uint8_t key_id, const std::vector<std::uint8_t>& secret);
    bool add(std::uint8_t key_id, const std::string& secret);
    bool add(std::uint8_t key_id, const std::vector<std::uint8_t>& secret,
             TimePoint valid_from, TimePoint valid_until);
    bool add(std::uint8_t key_id, const std::string& secret,
             TimePoint valid_from, TimePoint valid_until);

    std::vector<const AuthKey*> find_by_id(std::uint8_t key_id) const;
    const AuthKey* select_for_send(TimePoint now) const;

    std::size_t size() const;
    bool empty() const;
    void clear();
    std::vector<AuthKey> keys() const;

private:
    std::vector<AuthKey> keys_;
};

struct AuthResult {
    bool accepted{false};
    AuthError error{AuthError::Ok};
    OspfHeader header{};
    std::uint8_t matched_key_id{0};
    std::size_t lls_bytes{0};
    std::size_t digest_offset{0};

    explicit operator bool() const
    {
        return accepted;
    }
};

struct SignOptions {
    std::optional<std::uint8_t> key_id;
    std::uint32_t sequence{0};
    std::optional<std::uint32_t> source_address;
    TimePoint now{std::chrono::system_clock::now()};
};

struct SignResult {
    AuthError error{AuthError::Ok};
    std::vector<std::uint8_t> packet;
    std::uint8_t key_id{0};

    explicit operator bool() const
    {
        return error == AuthError::Ok;
    }
};

struct AuthConfig {
    std::uint32_t restart_window{1};
    bool validate_lls_tlvs{true};
};

class AuthEngine {
public:
    explicit AuthEngine(KeyRing keys, AuthConfig config = {});
    explicit AuthEngine(AuthConfig config = {});

    AuthResult verify(const std::uint8_t* data, std::size_t size,
                      std::optional<std::uint32_t> source_address = std::nullopt,
                      TimePoint now = std::chrono::system_clock::now());
    AuthResult verify(const std::vector<std::uint8_t>& packet,
                      std::optional<std::uint32_t> source_address = std::nullopt,
                      TimePoint now = std::chrono::system_clock::now());

    SignResult sign(std::vector<std::uint8_t> packet, const SignOptions& options);

    KeyRing& keys();
    const KeyRing& keys() const;
    const AuthConfig& config() const;
    void set_config(const AuthConfig& config);

    void clear_replay_state();
    void forget_neighbor(std::uint32_t area_id, std::uint32_t router_id);
    std::size_t replay_state_count() const;

private:
    struct ReplayKey {
        std::uint32_t area_id{0};
        std::uint32_t router_id{0};
        PacketType type{PacketType::Hello};

        bool operator<(const ReplayKey& other) const
        {
            return std::tie(area_id, router_id, type) <
                   std::tie(other.area_id, other.router_id, other.type);
        }
    };

    struct ReplayState {
        std::uint32_t last_sequence{0};
        std::uint64_t accepted_packets{0};
    };

    AuthError check_and_commit_sequence(const ReplayKey& key, std::uint32_t sequence);

    KeyRing keys_;
    AuthConfig config_;
    std::map<ReplayKey, ReplayState> replay_states_;
};

} // namespace ospf

#endif
