#ifndef RSVP_AUTH_RSVP_AUTH_H
#define RSVP_AUTH_RSVP_AUTH_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace rsvp {
namespace auth {

using Bytes = std::vector<std::uint8_t>;
using KeyIdentifier = std::uint64_t;

constexpr KeyIdentifier kMaxKeyIdentifier = 0x0000FFFFFFFFFFFFULL;
constexpr std::size_t kSha256DigestSize = 32U;
constexpr std::size_t kIntegrityObjectSize = 52U;
constexpr std::size_t kChallengeObjectSize = 16U;
constexpr std::size_t kRsvpCommonHeaderSize = 8U;
constexpr std::uint8_t kIntegrityClassNumber = 4U;
constexpr std::uint8_t kChallengeClassNumber = 64U;
constexpr std::uint8_t kIntegrityCType = 1U;
constexpr std::uint8_t kChallengeCType = 1U;

enum class MessageType : std::uint8_t {
    Path = 1,
    Resv = 2,
    ResvError = 3,
    ResvTear = 4,
    ResvConfirm = 5,
    Bundle = 12,
    IntegrityChallenge = 11,
    // RFC 3097 moves the Integrity Response message off type 12, which
    // RFC 2961 assigned to Bundle messages.
    IntegrityResponse = 25,
    IntegrityResponseLegacy = 12,
};

enum class AuthError : std::uint8_t {
    None = 0,
    InvalidArgument,
    MalformedMessage,
    InvalidVersion,
    InvalidMessageLength,
    MalformedObject,
    UnknownObject,
    MissingIntegrity,
    DuplicateIntegrity,
    InvalidIntegrity,
    MissingChallenge,
    DuplicateChallenge,
    InvalidChallenge,
    UnknownKey,
    DuplicateKey,
    KeyRevoked,
    KeyNotYetValid,
    KeyExpired,
    AuthenticationRequired,
    AuthenticationRevoked,
    DigestMismatch,
    Replay,
    SequenceRollback,
    SequenceWrap,
    SequenceExhausted,
    HandshakeRequired,
    ChallengeUnknown,
    ChallengeExpired,
    ChallengeReplayed,
    ChallengeMismatch,
    InvalidResponse,
    UnexpectedMessageType,
    PendingChallengeLimit,
};

const char* toString(AuthError error) noexcept;
const char* toString(MessageType type) noexcept;

// The RFC 2747 sequence number is carried in network byte order.  This
// implementation additionally treats the upper 32 bits as a restart epoch
// and the lower 32 bits as a per-epoch message counter.
struct SequenceNumber {
    std::uint32_t restart_epoch = 0;
    std::uint32_t message_counter = 0;

    static SequenceNumber fromUint64(std::uint64_t value) noexcept;
    static SequenceNumber fromParts(std::uint32_t epoch,
                                   std::uint32_t counter) noexcept;

    std::uint64_t toUint64() const noexcept;
};

bool operator==(const SequenceNumber& lhs, const SequenceNumber& rhs) noexcept;
bool operator!=(const SequenceNumber& lhs, const SequenceNumber& rhs) noexcept;
bool operator<(const SequenceNumber& lhs, const SequenceNumber& rhs) noexcept;
bool operator<=(const SequenceNumber& lhs, const SequenceNumber& rhs) noexcept;
bool operator>(const SequenceNumber& lhs, const SequenceNumber& rhs) noexcept;
bool operator>=(const SequenceNumber& lhs, const SequenceNumber& rhs) noexcept;

struct IntegrityObject {
    // Only bit 0, the Handshake Flag (HF), is currently defined.
    std::uint8_t flags = 0;
    KeyIdentifier key_id = 0;
    SequenceNumber sequence;
    std::array<std::uint8_t, kSha256DigestSize> digest{};

    bool handshake_flag() const noexcept { return (flags & 0x01U) != 0U; }
    void set_handshake_flag(bool enabled) noexcept {
        flags = static_cast<std::uint8_t>((flags & 0xfeU) |
                                          (enabled ? 0x01U : 0x00U));
    }
};

struct ChallengeObject {
    // The 16 reserved bits are required to be zero on the wire.
    std::uint16_t reserved = 0;
    KeyIdentifier key_id = 0;
    std::uint32_t cookie = 0;
};

struct RsvpObject {
    std::uint8_t class_num = 0;
    std::uint8_t c_type = 0;
    Bytes value;
};

struct ParsedIntegrity {
    IntegrityObject object;
    std::size_t object_offset = 0;
    std::size_t digest_offset = 0;
};

struct ParsedChallenge {
    ChallengeObject object;
    std::size_t object_offset = 0;
};

struct DecodedMessage {
    std::uint8_t version = 0;
    std::uint8_t common_flags = 0;
    MessageType type = MessageType::Path;
    std::uint16_t checksum = 0;
    std::uint8_t send_ttl = 0;
    std::uint8_t reserved = 0;
    std::uint16_t length = 0;
    std::size_t object_count = 0;
    std::vector<ParsedIntegrity> integrity;
    std::vector<ParsedChallenge> challenge;
};

// HMAC-SHA-256 implemented entirely with the C++17 standard library.
std::array<std::uint8_t, kSha256DigestSize> sha256Digest(
    const std::uint8_t* data, std::size_t length) noexcept;
std::array<std::uint8_t, kSha256DigestSize> hmacSha256(
    const std::uint8_t* key, std::size_t key_length,
    const std::uint8_t* data, std::size_t data_length) noexcept;
std::array<std::uint8_t, kSha256DigestSize> hmacSha256(
    const Bytes& key, const Bytes& data) noexcept;

// Constant-time comparison for fixed-size authentication values.
bool constantTimeEqual(const std::uint8_t* lhs, const std::uint8_t* rhs,
                       std::size_t length) noexcept;
bool constantTimeEqual(
    const std::array<std::uint8_t, kSha256DigestSize>& lhs,
    const std::array<std::uint8_t, kSha256DigestSize>& rhs) noexcept;

class MessageCodec {
public:
    // The encoder writes a valid RSVP common header, pads no object, and
    // rejects object values whose total object length is not a multiple of 4.
    static bool encode(MessageType type, const std::vector<RsvpObject>& objects,
                       Bytes& output, AuthError& error,
                       std::uint8_t send_ttl = 64,
                       std::uint8_t common_flags = 0);

    // Decoding validates the complete object chain, reserved fields, and
    // object lengths.  Object payloads other than INTEGRITY and CHALLENGE are
    // intentionally opaque to this library.
    static bool decode(const Bytes& message, DecodedMessage& decoded,
                       AuthError& error);

    static Bytes makeIntegrityObject(const IntegrityObject& integrity);
    static Bytes makeChallengeObject(const ChallengeObject& challenge);

    // Appends an INTEGRITY object to a complete unsigned RSVP message, fills
    // the digest slot with zeroes, computes HMAC-SHA-256 over the complete
    // message, and writes the result into the slot.
    static bool appendAndSign(Bytes& message, const IntegrityObject& integrity,
                              const Bytes& key, AuthError& error);

    // Inserts an INTEGRITY object at the start of the object chain (offset 8)
    // or appends it at the end (offset == message.size()).  This supports the
    // RFC 2747 Integrity Response ordering: <INTEGRITY> <CHALLENGE>.
    static bool insertAndSign(Bytes& message, std::size_t object_offset,
                              const IntegrityObject& integrity,
                              const Bytes& key, AuthError& error);

    // Verifies the digest of the single authenticated message.  The caller is
    // responsible for checking object cardinality and sequence state.
    static bool verifyIntegrity(const Bytes& message, const ParsedIntegrity& parsed,
                                const Bytes& key, AuthError& error);

private:
    static bool decodeInternal(const Bytes& message, DecodedMessage& decoded,
                               AuthError& error);
};

struct KeyMaterial {
    KeyIdentifier key_id = 0;
    Bytes secret;
    std::uint64_t valid_from_ms = 0;
    std::uint64_t valid_until_ms = UINT64_MAX;
    bool can_send = true;
    bool revoked = false;
};

struct SessionConfig {
    // Maximum reordering accepted below the highest valid sequence.  RFC 2747
    // calls this the receive window.  Values above 64 are clamped to 64.
    std::uint32_t replay_window = 64;
    std::uint64_t challenge_timeout_ms = 5000;
    std::uint32_t initial_restart_epoch = 1;
    std::uint32_t initial_message_counter = 0;
    bool require_authentication = true;
    bool challenge_on_restart_epoch_change = true;
    bool auto_issue_challenges = true;
    bool allow_legacy_response_type = false;
};

struct ChallengeTicket {
    Bytes message;
    KeyIdentifier key_id = 0;
    std::uint32_t cookie = 0;
};

struct ResponseTicket {
    Bytes message;
    KeyIdentifier key_id = 0;
    SequenceNumber sequence;
    std::uint32_t cookie = 0;
};

struct BuildResult {
    bool ok = false;
    Bytes message;
    AuthError error = AuthError::None;
    std::string detail;
    std::optional<SequenceNumber> sequence;

    explicit operator bool() const noexcept { return ok; }
};

struct VerifyResult {
    bool accepted = false;
    bool authenticated = false;
    bool handshake = false;
    AuthError error = AuthError::None;
    std::string detail;
    MessageType message_type = MessageType::Path;
    std::optional<SequenceNumber> sequence;

    // Populated when an unsigned Integrity Challenge has been accepted and
    // the local node must send the authenticated response.
    std::optional<Bytes> response_to_send;

    // Populated when the local node requires an Integrity Challenge to
    // resynchronize an authenticated peer.
    std::optional<Bytes> challenge_to_send;

    explicit operator bool() const noexcept { return accepted; }
};

class SessionManager {
public:
    explicit SessionManager(SessionConfig config = SessionConfig{});

    const SessionConfig& config() const noexcept { return config_; }

    // Installs a receive key.  A send key is selected from KeyMaterial::can_send.
    bool addKey(const std::string& peer, const KeyMaterial& key,
                std::uint64_t now_ms, AuthError* error = nullptr);

    // Installs a new send key and leaves the previous send key available for
    // receive authentication until now_ms + overlap_ms.  A zero overlap retires
    // the old key immediately for receive purposes.
    bool rotateKey(const std::string& peer, const KeyMaterial& new_key,
                   std::uint64_t now_ms, std::uint64_t overlap_ms,
                   AuthError* error = nullptr);

    bool revokeKey(const std::string& peer, KeyIdentifier key_id,
                   std::uint64_t now_ms);

    // Permanently disables plaintext fallback for this peer.  From this point
    // on, every normal message must carry a valid INTEGRITY object.
    void revokeAuthentication(const std::string& peer);
    void setAuthenticationRequired(const std::string& peer, bool required);

    // Simulates a local process restart: increments the 32-bit restart epoch,
    // loses all receive state and pending cookies, resets outgoing counters,
    // and proactively returns one challenge per usable receive key.
    std::vector<ChallengeTicket> restart(std::uint64_t now_ms,
                                         AuthError* error = nullptr);

    std::optional<ChallengeTicket> issueChallenge(const std::string& peer,
                                                  KeyIdentifier key_id,
                                                  std::uint64_t now_ms,
                                                  AuthError* error = nullptr);

    // Signs a complete RSVP message by appending an INTEGRITY object.  The
    // Handshake Flag is set by default because this sender can answer
    // challenges.
    BuildResult buildAuthenticatedMessage(
        const std::string& peer, MessageType type,
        const std::vector<RsvpObject>& objects, std::uint64_t now_ms,
        bool handshake_flag = true, std::uint8_t send_ttl = 64);

    // Builds the authenticated INTEGRITY_RESPONSE for an unsigned challenge.
    std::optional<ResponseTicket> respondToChallenge(
        const std::string& peer, const Bytes& challenge_message,
        std::uint64_t now_ms, AuthError* error = nullptr,
        std::string* detail = nullptr);

    // Processes an inbound message.  Integrity Challenges are answered
    // automatically through VerifyResult::response_to_send.  Normal messages
    // that require sequence resynchronization are rejected and may carry a
    // fresh or still-pending Integrity Challenge in challenge_to_send.
    VerifyResult process(const std::string& peer, const Bytes& message,
                         std::uint64_t now_ms);

    // Convenience aliases for hosts that prefer receive/send terminology.
    VerifyResult receive(const std::string& peer, const Bytes& message,
                         std::uint64_t now_ms) {
        return process(peer, message, now_ms);
    }
    VerifyResult processMessage(const std::string& peer, const Bytes& message,
                                std::uint64_t now_ms) {
        return process(peer, message, now_ms);
    }

private:
    struct Impl;
    SessionConfig config_;
    std::unique_ptr<Impl> impl_;

public:
    ~SessionManager();
    SessionManager(SessionManager&&) noexcept;
    SessionManager& operator=(SessionManager&&) noexcept;
    SessionManager(const SessionManager&) = delete;
    SessionManager& operator=(const SessionManager&) = delete;
};

using AuthEngine = SessionManager;
using IntegrityEngine = SessionManager;

}  // namespace auth
}  // namespace rsvp

#endif  // RSVP_AUTH_RSVP_AUTH_H
