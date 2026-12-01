#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ospfv3 {

constexpr std::size_t kOspfv3HeaderLength = 16;
constexpr std::size_t kLsaHeaderLength = 20;
constexpr std::size_t kAuthenticationTrailerFixedLength = 16;
constexpr std::size_t kSha256DigestLength = 32;
constexpr std::size_t kAuthenticationTrailerLengthSha256 =
    kAuthenticationTrailerFixedLength + kSha256DigestLength;

constexpr std::uint8_t kOspfv3Version = 3;
constexpr std::uint16_t kAuthenticationTypeHmacSha256 = 1;

// RFC 5613 L-bit and RFC 7166 AT-bit in the 24-bit OSPFv3 Options field.
constexpr std::uint32_t kOspfv3OptionLls = 0x000100U;
constexpr std::uint32_t kOspfv3OptionAuthenticationTrailer = 0x000400U;

constexpr std::uint16_t kLsaMaxAge = 3600;
constexpr std::uint32_t kLsaInitialSequenceNumber = 0x80000000U;

using Digest256 = std::array<std::uint8_t, kSha256DigestLength>;
using Ipv6Address = std::array<std::uint8_t, 16>;

enum class PacketType : std::uint8_t {
    Hello = 1,
    DatabaseDescription = 2,
    LinkStateRequest = 3,
    LinkStateUpdate = 4,
    LinkStateAcknowledgment = 5,
};

enum class LsaType : std::uint16_t {
    Router = 0x2001,
    Network = 0x2002,
    IntraAreaPrefix = 0x2009,
};

enum class ErrorCode : std::uint16_t {
    None = 0,

    TruncatedPacket,
    InvalidVersion,
    InvalidPacketType,
    InvalidPacketLength,
    InvalidReservedField,
    MissingAuthenticationTrailer,
    InvalidAuthenticationType,
    InvalidAuthenticationDataLength,
    AuthenticationLengthMismatch,
    AuthenticationBitMismatch,
    LlsBitMismatch,
    MalformedLls,

    UnknownSaId,
    ExpiredSaId,
    AuthenticationFailed,
    ReplayDetected,
    UnknownAdjacency,

    MalformedLinkStateUpdate,
    InvalidLsaLength,
    InvalidLsaAge,
    InvalidLsaSequence,
    LsaChecksumMismatch,
    UnsupportedLsaPayload,
    TooManyLsas,
    SelfOriginatedLsa,
    ExcessiveMaxAgeLsa,
};

const char* error_code_name(ErrorCode code) noexcept;

struct Status {
    ErrorCode code = ErrorCode::None;
    std::size_t offset = 0;
    std::string detail;

    [[nodiscard]] bool ok() const noexcept {
        return code == ErrorCode::None;
    }
};

class Sha256 {
public:
    Sha256();

    void update(const std::uint8_t* data, std::size_t length);
    Digest256 finish();

    static Digest256 digest(const std::uint8_t* data, std::size_t length);

private:
    void transform(const std::uint8_t* block);

    std::array<std::uint32_t, 8> state_;
    std::array<std::uint8_t, 64> buffer_;
    std::size_t buffer_length_;
    std::uint64_t total_bytes_;
    bool finalized_;
    Digest256 final_digest_;
};

class HmacSha256 {
public:
    explicit HmacSha256(const std::vector<std::uint8_t>& key);
    HmacSha256(const std::uint8_t* key, std::size_t key_length);

    void update(const std::uint8_t* data, std::size_t length);
    Digest256 finish();

    static Digest256 compute(
        const std::uint8_t* key,
        std::size_t key_length,
        const std::uint8_t* data,
        std::size_t data_length);

private:
    Sha256 inner_;
    std::array<std::uint8_t, 64> opad_;
};

struct Ospfv3Header {
    std::uint8_t version = 0;
    PacketType type = PacketType::Hello;
    std::uint16_t packet_length = 0;
    std::uint32_t router_id = 0;
    std::uint32_t area_id = 0;
    std::uint16_t checksum = 0;
    std::uint8_t instance_id = 0;
    std::uint8_t reserved = 0;
};

struct AuthenticationTrailer {
    std::uint16_t auth_type = 0;
    std::uint16_t auth_data_length = 0;
    std::uint32_t sa_id = 0;
    std::uint64_t sequence_number = 0;
    Digest256 digest{};
    std::size_t offset = 0;
};

struct LsaRecord {
    std::uint16_t ls_age = 0;
    std::uint16_t ls_type = 0;
    std::uint32_t link_state_id = 0;
    std::uint32_t advertising_router = 0;
    std::uint32_t ls_sequence_number = 0;
    std::uint16_t ls_checksum = 0;
    std::uint16_t length = 0;
    std::size_t offset = 0;
    std::size_t body_length = 0;
    std::size_t element_count = 0;
    bool recognized_type = false;
    bool max_age = false;
};

struct ParsedOspfv3Packet {
    Ospfv3Header header{};
    AuthenticationTrailer auth{};
    std::uint32_t options = 0;
    bool has_options = false;
    bool lls_present = false;
    std::size_t lls_offset = 0;
    std::size_t lls_length = 0;
    std::vector<LsaRecord> lsas;
};

struct SecurityAssociation {
    std::vector<std::uint8_t> key;
    bool expired = false;
};

struct VerificationPolicy {
    std::uint32_t local_router_id = 0;
    bool require_known_adjacency = false;
    std::unordered_set<std::uint32_t> adjacent_router_ids;
    std::unordered_map<std::uint32_t, SecurityAssociation> security_associations;
    std::size_t max_lsas_per_update = 128;
    std::size_t max_max_age_lsas_per_update = 8;
};

class ReplayWindow {
public:
    struct Key {
        std::uint32_t router_id = 0;
        std::uint8_t instance_id = 0;
        PacketType packet_type = PacketType::Hello;

        bool operator<(const Key& other) const noexcept {
            if (router_id != other.router_id) {
                return router_id < other.router_id;
            }
            if (instance_id != other.instance_id) {
                return instance_id < other.instance_id;
            }
            return static_cast<std::uint8_t>(packet_type) <
                   static_cast<std::uint8_t>(other.packet_type);
        }
    };

    [[nodiscard]] bool acceptable(
        const Key& key,
        std::uint64_t sequence_number) const;
    void commit(const Key& key, std::uint64_t sequence_number);
    void clear() noexcept;

private:
    std::map<Key, std::uint64_t> highest_sequence_;
};

struct VerificationResult {
    bool accepted = false;
    Status status;
    ParsedOspfv3Packet packet;

    explicit operator bool() const noexcept {
        return accepted;
    }
};

Status parse_packet(
    const std::uint8_t* payload,
    std::size_t total_length,
    ParsedOspfv3Packet& packet);

std::uint16_t compute_lsa_checksum(
    const std::uint8_t* lsa,
    std::size_t length);

bool verify_lsa_checksum(
    const std::uint8_t* lsa,
    std::size_t length);

// Computes the RFC 7166 Section 4.5 HMAC-SHA-256 value. The supplied buffer
// must contain the complete OSPFv3 packet, optional LLS block, and AT.
Status compute_authentication_digest(
    const std::uint8_t* packet,
    std::size_t total_length,
    std::size_t authentication_trailer_offset,
    const Ipv6Address& source_address,
    const std::vector<std::uint8_t>& key,
    Digest256& digest);

class Ospfv3Verifier {
public:
    explicit Ospfv3Verifier(VerificationPolicy policy);

    VerificationResult verify(
        const std::uint8_t* payload,
        std::size_t total_length,
        const Ipv6Address& source_address);

    [[nodiscard]] const VerificationPolicy& policy() const noexcept {
        return policy_;
    }

    void reset_replay_state() noexcept;

private:
    VerificationPolicy policy_;
    ReplayWindow replay_window_;
};

}  // namespace ospfv3
