#ifndef MLE_GUARD_MLE_GUARD_HPP
#define MLE_GUARD_MLE_GUARD_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace mle_guard {

inline constexpr uint8_t kSecuritySuiteAuxiliary = 0x00;
inline constexpr uint8_t kSecuritySuitePlaintext = 0xFF;

// Security Control: security level 5 (ENC-MIC-32) and Key ID Mode 2.
inline constexpr uint8_t kAuxSecurityControlFixed = 0x15;
inline constexpr uint8_t kSecurityLevelEncMic32 = 5;
inline constexpr uint8_t kKeyIdMode2 = 2;

inline constexpr size_t kAuxSecurityHeaderSize = 10;
inline constexpr size_t kCcmNonceSize = 13;
inline constexpr size_t kLevel5MicSize = 4;
inline constexpr uint32_t kCounterSaturation = 0xFFFFFFFFu;
inline constexpr uint64_t kDefaultChallengeTtlMs = 30000;

using Bytes = std::vector<uint8_t>;
using Eui64 = std::array<uint8_t, 8>;

// A small C++17 non-owning byte view. The library never stores a view beyond
// the synchronous call that receives it, except for TLV views in a result
// whose owned payload is retained by the same result.
class ByteView {
public:
    static constexpr size_t npos = static_cast<size_t>(-1);

    constexpr ByteView() noexcept = default;
    ByteView(const uint8_t* data, size_t size) noexcept : data_(data), size_(size) {}
    ByteView(const Bytes& bytes) noexcept : data_(bytes.data()), size_(bytes.size()) {}
    template <size_t N>
    ByteView(const std::array<uint8_t, N>& bytes) noexcept
        : data_(bytes.data()), size_(N) {}

    const uint8_t* data() const noexcept { return data_; }
    size_t size() const noexcept { return size_; }
    bool empty() const noexcept { return size_ == 0; }
    uint8_t operator[](size_t index) const noexcept { return data_[index]; }
    const uint8_t* begin() const noexcept { return data_; }
    const uint8_t* end() const noexcept { return data_ + size_; }

    ByteView subspan(size_t offset, size_t count = npos) const noexcept {
        if (offset > size_) {
            return {};
        }
        const size_t available = size_ - offset;
        if (count == npos || count > available) {
            count = available;
        }
        return ByteView(data_ + offset, count);
    }

private:
    const uint8_t* data_ = nullptr;
    size_t size_ = 0;
};

inline uint16_t loadBe16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t loadBe32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline uint32_t loadLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline void storeBe16(uint8_t* p, uint16_t value) noexcept {
    p[0] = static_cast<uint8_t>(value >> 8);
    p[1] = static_cast<uint8_t>(value);
}

inline void storeBe32(uint8_t* p, uint32_t value) noexcept {
    p[0] = static_cast<uint8_t>(value >> 24);
    p[1] = static_cast<uint8_t>(value >> 16);
    p[2] = static_cast<uint8_t>(value >> 8);
    p[3] = static_cast<uint8_t>(value);
}

inline void storeLe32(uint8_t* p, uint32_t value) noexcept {
    p[0] = static_cast<uint8_t>(value);
    p[1] = static_cast<uint8_t>(value >> 8);
    p[2] = static_cast<uint8_t>(value >> 16);
    p[3] = static_cast<uint8_t>(value >> 24);
}

enum class RejectReason : uint8_t {
    None = 0,
    EmptyFrame,
    UnknownSecuritySuite,
    PlaintextCommandNotAllowed,
    MissingCcmCallback,
    AuxHeaderTruncated,
    InvalidSecurityControl,
    ProtectedPayloadTruncated,
    MleCommandTruncated,
    CcmAuthenticationFailed,
    TlvHeaderTruncated,
    ExtendedLengthTruncated,
    TlvLengthOverflow,
    TlvValueTruncated,
    DuplicateCriticalTlv,
    InvalidSourceAddressTlv,
    SourceAddressMismatch,
    InvalidChallengeTlv,
    InvalidResponseTlv,
    InvalidLeaderDataTlv,
    InvalidMleFrameCounterTlv,
    ResponseWithoutChallenge,
    ChallengeAddressMismatch,
    ChallengeExpired,
    LinkAcceptWithoutChallenge,
    StaleKeySequence,
    CounterSaturated,
    CounterReplay,
    InternalError
};

const char* rejectReasonName(RejectReason reason) noexcept;

// Thread/OpenThread MLE TLV type numbers used by this implementation.
enum class TlvType : uint8_t {
    SourceAddress = 0,
    Mode = 1,
    Timeout = 2,
    Challenge = 3,
    Response = 4,
    LinkFrameCounter = 5,
    LinkQuality = 6,
    NetworkParameter = 7,
    MleFrameCounter = 8,
    Route = 9,
    Address16 = 10,
    LeaderData = 11,
    NetworkData = 12,
    TlvRequest = 13,
    ScanMask = 14,
    Connectivity = 15
};

// MLE command byte carried immediately before the TLV sequence in the
// wire convention accepted by MleGuard.
enum class MleCommand : uint8_t {
    LinkRequest = 0,
    LinkAccept = 1,
    LinkAcceptAndRequest = 2,
    LinkReject = 3,
    Advertisement = 4,
    DataRequest = 5,
    DataResponse = 6,
    ParentRequest = 7,
    ParentResponse = 8,
    ChildIdRequest = 9,
    ChildIdResponse = 10,
    ChildUpdateRequest = 11,
    ChildUpdateResponse = 12,
    Announce = 13,
    Unknown = 0xFF
};

struct AuxSecurityHeader {
    uint8_t security_control = 0;
    uint8_t security_level = 0;
    uint8_t key_id_mode = 0;
    uint32_t frame_counter = 0;  // Decoded little-endian.
    uint32_t key_source = 0;     // Decoded big-endian; current Key Sequence.
    uint8_t key_index = 0;
};

struct LeaderData {
    uint32_t partition_id = 0;
    uint8_t data_version = 0;
    uint8_t stable_data_version = 0;
    uint8_t leader_router_id = 0;
    uint8_t leader_weight = 0;
};

struct Tlv {
    uint8_t type = 0;
    uint16_t length = 0;
    size_t header_size = 0;
    size_t value_offset = 0;
    ByteView value;
};

// Input to the platform AES-128-CCM* callback. All views remain valid only
// for the duration of the callback invocation.
struct CcmRequest {
    Eui64 source_address{};
    AuxSecurityHeader security{};
    std::array<uint8_t, kCcmNonceSize> nonce{};
    ByteView aad;
    ByteView ciphertext;  // Protected TLV/command payload, excluding MIC.
    ByteView mic;         // Trailing MIC for Security Level 5 (4 bytes).
    uint8_t mic_length = kLevel5MicSize;
};

// The integrator supplies the real AES-128-CCM* implementation (for example
// a hardware crypto driver or a platform crypto library). Returning false
// means MIC verification or key selection failed. On success, plaintext must
// contain the decrypted MLE command and TLV bytes.
using CcmDecryptCallback =
    std::function<bool(const CcmRequest& request, Bytes& plaintext)>;

struct MleGuardConfig {
    // When true, the first byte of the decoded payload is the MLE command and
    // the remaining bytes are the TLV sequence. When false, FrameInput.command_hint
    // supplies the command and the whole payload is the TLV sequence.
    bool command_prefix = true;

    // Plaintext suite 0xFF is restricted to these bootstrap commands.
    std::vector<MleCommand> plaintext_allowed_commands = {
        MleCommand::LinkRequest};

    uint64_t challenge_ttl_ms = kDefaultChallengeTtlMs;
    bool enforce_source_address_binding = true;
    bool enforce_challenge_binding = true;

    // TLV types that may appear at most once in one MLE message.
    std::vector<uint8_t> critical_tlv_types = {
        static_cast<uint8_t>(TlvType::SourceAddress),
        static_cast<uint8_t>(TlvType::Mode),
        static_cast<uint8_t>(TlvType::Challenge),
        static_cast<uint8_t>(TlvType::Response),
        static_cast<uint8_t>(TlvType::MleFrameCounter),
        static_cast<uint8_t>(TlvType::LeaderData)};
};

struct FrameInput {
    ByteView frame;
    Eui64 source_eui64{};
    CcmDecryptCallback ccm;
    uint64_t now_ms = 0;
    MleCommand command_hint = MleCommand::Unknown;
};

struct VerificationResult {
    bool accepted = false;
    RejectReason reason = RejectReason::None;
    std::string detail;

    MleCommand command = MleCommand::Unknown;
    std::optional<AuxSecurityHeader> security;
    std::vector<Tlv> tlvs;

    // Owns the decoded command+TLV payload referenced by Tlv::value.
    Bytes payload;

    std::optional<Eui64> source_address_tlv;
    std::optional<Bytes> challenge;
    std::optional<Bytes> response;
    std::optional<LeaderData> leader_data;
    std::optional<uint32_t> mle_frame_counter_tlv;

    uint32_t key_sequence = 0;
    uint32_t frame_counter = 0;

    const Tlv* findTlv(TlvType type) const;
};

struct NeighborState {
    Eui64 address{};
    bool has_security_state = false;
    uint32_t key_sequence = 0;
    uint32_t mle_frame_counter = 0;
    uint64_t accepted_frame_count = 0;
    uint64_t last_seen_ms = 0;
};

class NeighborTable {
public:
    NeighborState* find(const Eui64& address);
    const NeighborState* find(const Eui64& address) const;
    NeighborState& getOrCreate(const Eui64& address);
    bool erase(const Eui64& address);
    size_t size() const noexcept;
    void clear();
    const std::map<Eui64, NeighborState>& all() const noexcept { return neighbors_; }

private:
    std::map<Eui64, NeighborState> neighbors_;
};

struct PendingChallenge {
    Eui64 address{};
    Bytes value;
    uint64_t created_at_ms = 0;
    uint64_t expires_at_ms = 0;
};

enum class ChallengeMatch {
    NotFound,
    Expired,
    AddressMismatch,
    Matched
};

class ChallengeRegistry {
public:
    void registerChallenge(const Eui64& address, ByteView value,
                           uint64_t now_ms, uint64_t ttl_ms);
    ChallengeMatch inspectResponse(const Eui64& address, ByteView response,
                                   uint64_t now_ms) const;
    bool consumeMatching(const Eui64& address, ByteView response,
                         uint64_t now_ms);
    bool hasValidChallenge(const Eui64& address, uint64_t now_ms) const;
    void expire(uint64_t now_ms);
    void clear() noexcept;
    size_t size() const noexcept;

private:
    std::vector<PendingChallenge> challenges_;
};

class MleGuard {
public:
    explicit MleGuard(MleGuardConfig config = {});

    VerificationResult verify(const FrameInput& input);

    NeighborTable& neighbors() noexcept { return neighbors_; }
    const NeighborTable& neighbors() const noexcept { return neighbors_; }
    ChallengeRegistry& challenges() noexcept { return challenges_; }
    const ChallengeRegistry& challenges() const noexcept { return challenges_; }
    const MleGuardConfig& config() const noexcept { return config_; }

    // Allows the protocol stack to bind a challenge that it generated while
    // sending an outbound MLE request to a peer address.
    void registerOutboundChallenge(const Eui64& peer_address, ByteView challenge,
                                   uint64_t now_ms, uint64_t ttl_ms) {
        challenges_.registerChallenge(peer_address, challenge, now_ms, ttl_ms);
    }

private:
    MleGuardConfig config_;
    NeighborTable neighbors_;
    ChallengeRegistry challenges_;
};

bool decodeAuxSecurityHeader(ByteView frame, size_t offset,
                             AuxSecurityHeader& header, RejectReason& error);
std::array<uint8_t, kCcmNonceSize> buildCcmNonce(const Eui64& source_address,
                                                 uint32_t frame_counter,
                                                 uint8_t security_level);
bool parseTlvSequence(ByteView payload, std::vector<Tlv>& output,
                      RejectReason& error, std::string* detail = nullptr);
const Tlv* findTlv(const std::vector<Tlv>& tlvs, TlvType type);
bool eui64Equal(const Eui64& left, const Eui64& right) noexcept;

}  // namespace mle_guard

#endif  // MLE_GUARD_MLE_GUARD_HPP
