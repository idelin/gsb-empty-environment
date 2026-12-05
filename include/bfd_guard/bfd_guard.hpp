#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace bfd_guard {

inline constexpr std::size_t kBasicHeaderSize = 24;
inline constexpr std::size_t kSha1AuthSectionSize = 28;
inline constexpr std::size_t kSha1DigestSize = 20;
inline constexpr std::size_t kSha1KeySlotSize = 20;
inline constexpr std::size_t kSha1AuthOffset = 24;
inline constexpr std::size_t kSha1SequenceOffset = 28;
inline constexpr std::size_t kSha1DigestOffset = 32;
inline constexpr std::size_t kSha1PacketSize = kBasicHeaderSize + kSha1AuthSectionSize;
inline constexpr std::uint8_t kProtocolVersion = 1;

inline constexpr std::uint8_t kStateMask = 0xC0;
inline constexpr std::uint8_t kStateShift = 6;
inline constexpr std::uint8_t kFlagPoll = 0x20;
inline constexpr std::uint8_t kFlagFinal = 0x10;
inline constexpr std::uint8_t kFlagControlPlaneIndependent = 0x08;
inline constexpr std::uint8_t kFlagAuthenticationPresent = 0x04;
inline constexpr std::uint8_t kFlagDemand = 0x02;
inline constexpr std::uint8_t kFlagMultipointM = 0x01;

enum class AuthType : std::uint8_t {
    None = 0,
    KeyedSha1 = 4,
    MeticulousKeyedSha1 = 5,
};

enum class SessionState : std::uint8_t {
    AdminDown = 0,
    Down = 1,
    Init = 2,
    Up = 3,
    Unknown = 0xFF,
};

enum class ParseError : std::uint8_t {
    None = 0,
    EmptyInput,
    TruncatedHeader,
    BadVersion,
    LengthBelowHeader,
    LengthExceedsInput,
    ExactLengthMismatch,
    UnexpectedTrailingData,
    TruncatedAuthHeader,
    TruncatedAuthDigest,
    UnsupportedAuthType,
    InvalidAuthLength,
    AuthLengthMismatch,
    NonzeroAuthReserved,
};

enum class RejectReason : std::uint8_t {
    None = 0,
    MalformedPacket,
    InvalidVersion,
    TruncatedPacket,
    InvalidLength,
    UnsupportedAuthType,
    InvalidAuthLength,
    TruncatedAuthentication,
    AuthBitCleared,
    AuthenticationMissing,
    NoDigestCallback,
    UnknownKeyId,
    KeyTooLong,
    DigestMismatch,
    DigestCallbackError,
    SequenceWindowOutside,
    ZeroMyDiscriminator,
    LocalDiscriminatorMismatch,
    YourDiscriminatorMismatch,
    UpZeroYourDiscriminator,
    PeerDiscriminatorChanged,
    PollFinalConflict,
    InvalidTimer,
    PolicyRejected,
};

struct Flags {
    std::uint8_t raw = 0;
    SessionState state = SessionState::Down;
    bool poll = false;
    bool final_bit = false;
    bool control_plane_independent = false;
    bool authentication_present = false;
    bool demand = false;
    bool multipoint_m = false;

    static Flags decode(std::uint8_t raw_flags);
    std::uint8_t encode() const;
};

struct AuthSection {
    AuthType type = AuthType::None;
    std::uint8_t section_length = 0;
    std::uint8_t key_id = 0;
    std::uint8_t reserved = 0;
    std::uint32_t sequence = 0;
    std::array<std::uint8_t, kSha1DigestSize> digest{};
};

struct BfdPacket {
    std::uint8_t version = kProtocolVersion;
    std::uint8_t diagnostic = 0;
    Flags flags{};
    std::uint8_t detect_mult = 0;
    std::uint8_t length = 0;
    std::uint32_t my_discriminator = 0;
    std::uint32_t your_discriminator = 0;
    std::uint32_t desired_min_tx_interval = 0;
    std::uint32_t required_min_rx_interval = 0;
    std::uint32_t required_min_echo_rx_interval = 0;
    bool has_authentication = false;
    AuthSection authentication{};
    std::vector<std::uint8_t> bytes;
};

struct ParseOptions {
    bool require_exact_wire_length = true;
    bool reject_nonzero_auth_reserved = false;
};

struct ParseResult {
    bool ok = false;
    ParseError error = ParseError::None;
    std::string message;
    BfdPacket packet;
};

using DigestCalculator = std::function<std::array<std::uint8_t, kSha1DigestSize>(
    const std::uint8_t* packet, std::size_t length)>;

ParseResult parsePacket(const std::uint8_t* data, std::size_t size,
                        ParseOptions options = {});
ParseResult parsePacket(const std::vector<std::uint8_t>& packet,
                        ParseOptions options = {});

std::uint32_t readBigEndian32(const std::uint8_t* data);
void writeBigEndian32(std::uint8_t* data, std::uint32_t value);
std::string toHex(const std::uint8_t* data, std::size_t size);
std::string toHex(const std::vector<std::uint8_t>& data);

class SequenceWindow {
public:
    SequenceWindow() = default;
    SequenceWindow(bool meticulous, std::uint32_t initial_sequence, bool known);

    bool known() const noexcept;
    bool meticulous() const noexcept;
    std::uint32_t base() const noexcept;
    void setMeticulous(bool meticulous) noexcept;
    void reset(std::uint32_t sequence) noexcept;

    static std::uint32_t circularDistance(std::uint32_t from, std::uint32_t to) noexcept;
    static bool contains(std::uint32_t sequence, std::uint32_t base,
                         std::uint8_t detect_multiplier, bool meticulous) noexcept;

    bool contains(std::uint32_t sequence, std::uint8_t detect_multiplier) const noexcept;
    bool observe(std::uint32_t sequence, std::uint8_t detect_multiplier) noexcept;

private:
    bool known_ = false;
    bool meticulous_ = false;
    std::uint32_t receive_auth_sequence_ = 0;
};

class KeyRegistry {
public:
    bool install(std::uint8_t key_id, std::vector<std::uint8_t> key);
    bool install(std::uint8_t key_id, const std::uint8_t* key, std::size_t length);
    bool remove(std::uint8_t key_id);
    bool contains(std::uint8_t key_id) const;
    bool find(std::uint8_t key_id, std::vector<std::uint8_t>& key) const;
    std::vector<std::uint8_t> keyIds() const;
    std::size_t size() const;
    void clear();

private:
    std::map<std::uint8_t, std::vector<std::uint8_t>> keys_;
};

struct TimerPolicy {
    bool enforce_nonzero_desired_tx = true;
    std::uint32_t min_desired_tx_interval_us = 1;
    std::uint32_t max_desired_tx_interval_us = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t min_required_rx_interval_us = 0;
    std::uint32_t max_required_rx_interval_us = std::numeric_limits<std::uint32_t>::max();
    std::uint32_t min_echo_rx_interval_us = 0;
    std::uint32_t max_echo_rx_interval_us = std::numeric_limits<std::uint32_t>::max();
    bool reject_poll_final_conflict = true;
};

struct GuardConfig {
    std::uint32_t local_discriminator = 0;
    DigestCalculator digest;
    TimerPolicy timers{};
    bool enforce_discriminators = true;
    bool lock_peer_discriminator = true;
    bool reject_zero_your_in_up = true;
    bool allow_multipoint_zero_your = false;
};

struct SessionSnapshot {
    bool authentication_established = false;
    AuthType auth_type = AuthType::None;
    std::uint8_t latest_key_id = 0;
    bool sequence_known = false;
    std::uint32_t receive_auth_sequence = 0;
    std::uint32_t peer_discriminator = 0;
    SessionState remote_state = SessionState::Unknown;
    std::uint64_t accepted_packets = 0;
    std::uint64_t rejected_packets = 0;
    bool outgoing_poll_outstanding = false;
};

struct GuardResult {
    bool accepted = false;
    RejectReason reason = RejectReason::None;
    ParseError parse_error = ParseError::None;
    std::string detail;
    BfdPacket packet;
    bool should_reply_final = false;
    bool session_state_changed = false;
    SessionState previous_remote_state = SessionState::Unknown;
    SessionState remote_state = SessionState::Unknown;
    std::uint8_t key_id = 0;
    std::uint32_t sequence = 0;
    bool sequence_updated = false;
    SessionSnapshot snapshot;
};

class BfdSessionGuard {
public:
    explicit BfdSessionGuard(GuardConfig config);

    bool addKey(std::uint8_t key_id, std::vector<std::uint8_t> key);
    bool addKey(std::uint8_t key_id, const std::uint8_t* key, std::size_t length);
    bool removeKey(std::uint8_t key_id);
    bool hasKey(std::uint8_t key_id) const;
    std::vector<std::uint8_t> keyIds() const;
    const KeyRegistry& keys() const;

    GuardResult handle(const std::vector<std::uint8_t>& packet);
    GuardResult handle(const std::uint8_t* packet, std::size_t length);

    void resetSequenceWindow();
    void noteOutgoingPoll();
    void noteOutgoingFinal();
    bool outgoingPollOutstanding() const noexcept;
    SessionSnapshot snapshot() const;

private:
    GuardResult reject(const BfdPacket& packet, RejectReason reason,
                        const std::string& detail) const;
    GuardResult rejectParse(const ParseResult& result) const;
    RejectReason validateProtocolPolicy(const BfdPacket& packet,
                                        std::string& detail) const;
    bool authenticate(const BfdPacket& packet, const std::vector<std::uint8_t>& key,
                      std::string& detail,
                      RejectReason& reason) const;

    GuardConfig config_;
    KeyRegistry keys_;
    bool sequence_known_ = false;
    std::uint32_t receive_auth_sequence_ = 0;
    AuthType observed_auth_type_ = AuthType::None;
    bool authentication_established_ = false;
    std::uint8_t latest_key_id_ = 0;
    std::uint32_t peer_discriminator_ = 0;
    SessionState remote_state_ = SessionState::Unknown;
    mutable std::uint64_t accepted_count_ = 0;
    mutable std::uint64_t rejected_count_ = 0;
    bool outgoing_poll_outstanding_ = false;
    bool incoming_poll_pending_final_ = false;
};

struct PacketFields {
    std::uint8_t diagnostic = 0;
    SessionState state = SessionState::Up;
    bool poll = false;
    bool final_bit = false;
    bool control_plane_independent = false;
    bool demand = false;
    bool multipoint_m = false;
    std::uint8_t detect_mult = 3;
    std::uint32_t my_discriminator = 1001;
    std::uint32_t your_discriminator = 2002;
    std::uint32_t desired_min_tx_interval = 1'000'000;
    std::uint32_t required_min_rx_interval = 1'000'000;
    std::uint32_t required_min_echo_rx_interval = 0;
};

struct AuthCredentials {
    AuthType type = AuthType::MeticulousKeyedSha1;
    std::uint8_t key_id = 1;
    std::uint32_t sequence = 1;
    std::vector<std::uint8_t> key;
};

std::vector<std::uint8_t> buildSha1Packet(const PacketFields& fields,
                                         const AuthCredentials& auth,
                                         const DigestCalculator& digest);

std::vector<std::uint8_t> makeDigestInput(const BfdPacket& packet,
                                         const std::vector<std::uint8_t>& key);

bool constantTimeEqual(const std::array<std::uint8_t, kSha1DigestSize>& left,
                      const std::array<std::uint8_t, kSha1DigestSize>& right) noexcept;

} // namespace bfd_guard
