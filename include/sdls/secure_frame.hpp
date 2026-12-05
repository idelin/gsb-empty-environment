#pragma once

#include "sdls/crypto.hpp"

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace sdls {

constexpr std::size_t kPrimaryHeaderSize = 8;
constexpr std::size_t kSpiSize = 2;
constexpr std::size_t kSequenceNumberSize = 8;
constexpr std::size_t kAuthenticationSecurityHeaderSize = kSpiSize + kSequenceNumberSize;
constexpr std::size_t kAeadSecurityHeaderSize = kSpiSize + kGcmIvSize;
constexpr std::size_t kSecurityTrailerSize = kGcmTagSize;
constexpr std::size_t kMaxReplayWindowWidth = 1024;

enum class SecurityMode : std::uint8_t {
    Authentication = 1,
    AuthenticatedEncryption = 2,
    EncryptionOnly = 3
};

enum class SaState : std::uint8_t {
    Unkeyed = 0,
    Keyed = 1,
    Operational = 2,
    Expired = 3
};

enum class ErrorCode : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    InvalidPrimaryHeader,
    TruncatedFrame,
    FrameLengthMismatch,
    FrameTooLarge,
    UnknownSpi,
    SaAlreadyExists,
    SaNotFound,
    SaNotOperational,
    InvalidStateTransition,
    SecurityModeMismatch,
    UnauthenticatedModeForbidden,
    ScidMismatch,
    VcidMismatch,
    ReplayExpired,
    ReplayDuplicate,
    SequenceExhausted,
    SequenceReuse,
    AuthenticationFailed,
    CryptoFailure,
    InternalError
};

const char* errorCodeName(ErrorCode code) noexcept;

struct Status {
    ErrorCode code = ErrorCode::Ok;
    std::string message;
    std::size_t offset = 0;

    bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return ok(); }

    static Status success();
    static Status failure(ErrorCode code, std::string message, std::size_t offset = 0);
};

template <typename T>
struct Result {
    Status status;
    std::optional<T> value;

    bool ok() const noexcept { return status.ok() && value.has_value(); }
    explicit operator bool() const noexcept { return ok(); }

    T& operator*() { return *value; }
    const T& operator*() const { return *value; }
    T* operator->() { return &*value; }
    const T* operator->() const { return &*value; }

    static Result success(T result) {
        Result output;
        output.status = Status::success();
        output.value = std::move(result);
        return output;
    }

    static Result failure(Status error) {
        Result output;
        output.status = std::move(error);
        return output;
    }

    static Result failure(ErrorCode code, std::string message, std::size_t offset = 0) {
        return failure(Status::failure(code, std::move(message), offset));
    }
};

struct ChannelId {
    std::uint16_t spacecraft_id = 0;
    std::uint8_t virtual_channel_id = 0;

    bool operator==(const ChannelId& other) const noexcept {
        return spacecraft_id == other.spacecraft_id &&
               virtual_channel_id == other.virtual_channel_id;
    }
};

struct PrimaryHeader {
    std::uint8_t version = 0;
    std::uint16_t spacecraft_id = 0;
    std::uint8_t virtual_channel_id = 0;
    std::uint8_t operational_control = 0;
    std::uint8_t master_channel_frame_count = 0;
    std::uint8_t virtual_channel_frame_count = 0;
    std::uint16_t frame_length = 0;
    std::uint16_t idle_bits = 0;
};

struct SecurityHeader {
    std::uint16_t spi = 0;
    GcmIv iv{};
    std::uint64_t sequence_number = 0;
};

struct TransferFrame {
    SecurityMode mode = SecurityMode::Authentication;
    PrimaryHeader header;
    SecurityHeader security;
    std::vector<std::uint8_t> payload;
    AuthTag tag{};
};

class FrameCodec {
public:
    static Status validatePrimaryHeader(const PrimaryHeader& header);
    static std::array<std::uint8_t, kPrimaryHeaderSize> serializePrimaryHeader(
        const PrimaryHeader& header);
    static std::array<std::uint8_t, kPrimaryHeaderSize> serializeAadPrimaryHeader(
        const PrimaryHeader& header);
    static Result<PrimaryHeader> parsePrimaryHeader(const std::uint8_t* bytes,
                                                     std::size_t size);

    static std::size_t securityHeaderSize(SecurityMode mode) noexcept;
    static Result<SecurityHeader> parseSecurityHeader(const std::uint8_t* bytes,
                                                     std::size_t size,
                                                     SecurityMode mode);
    static std::vector<std::uint8_t> serializeSecurityHeader(const SecurityHeader& header,
                                                             SecurityMode mode);
    static std::uint64_t replaySequenceNumber(const SecurityHeader& header,
                                              SecurityMode mode) noexcept;

    static std::vector<std::uint8_t> buildAad(const PrimaryHeader& header,
                                              const SecurityHeader& security,
                                              SecurityMode mode);

    static Result<TransferFrame> parse(const std::vector<std::uint8_t>& frame,
                                       SecurityMode mode);

    static Result<std::vector<std::uint8_t>> assemble(
        PrimaryHeader header,
        const SecurityHeader& security,
        SecurityMode mode,
        const std::vector<std::uint8_t>& payload,
        const AuthTag& tag);
};

struct SaConfig {
    std::uint16_t spi = 0;
    SecurityMode mode = SecurityMode::AuthenticatedEncryption;
    std::vector<ChannelId> allowed_channels;
    std::size_t replay_window_width = 64;
    std::uint64_t max_frame_count = std::numeric_limits<std::uint64_t>::max();
    std::array<std::uint8_t, 4> tx_iv_prefix{};
};

struct SaSnapshot {
    std::uint16_t spi = 0;
    SaState state = SaState::Unkeyed;
    SecurityMode mode = SecurityMode::AuthenticatedEncryption;
    std::vector<ChannelId> allowed_channels;
    std::size_t replay_window_width = 0;
    std::uint64_t max_frame_count = 0;
    bool has_transmitted = false;
    std::uint64_t highest_transmitted_sequence = 0;
    bool has_received = false;
    std::uint64_t highest_authenticated_sequence = 0;
};

class SecurityEngine {
public:
    SecurityEngine();
    ~SecurityEngine();

    SecurityEngine(const SecurityEngine&) = delete;
    SecurityEngine& operator=(const SecurityEngine&) = delete;

    Status createSa(const SaConfig& config);
    Status installKey(std::uint16_t spi, const Aes128Key& key);
    Status activate(std::uint16_t spi);
    Status expire(std::uint16_t spi);
    Status deleteSa(std::uint16_t spi);

    Status rekey(std::uint16_t old_spi,
                 std::uint16_t new_spi,
                 const Aes128Key& new_key,
                 bool activate_new_sa = true);

    std::optional<SaSnapshot> inspectSa(std::uint16_t spi) const;

    Result<std::vector<std::uint8_t>> protect(std::uint16_t spi,
                                              PrimaryHeader header,
                                              const std::vector<std::uint8_t>& plaintext);

    Result<std::vector<std::uint8_t>> protectWithSequence(
        std::uint16_t spi,
        PrimaryHeader header,
        const std::vector<std::uint8_t>& plaintext,
        std::uint64_t sequence_number);

    Status decryptInto(std::uint16_t spi,
                       const std::vector<std::uint8_t>& frame,
                       std::vector<std::uint8_t>& plaintext);

    Status decryptInto(std::uint16_t spi,
                       const std::vector<std::uint8_t>& frame,
                       SecurityMode observed_wire_mode,
                       std::vector<std::uint8_t>& plaintext);

    Result<std::vector<std::uint8_t>> unprotect(std::uint16_t spi,
                                                const std::vector<std::uint8_t>& frame);

private:
    struct SaRecord;

    Status protectImpl(std::uint16_t spi,
                       PrimaryHeader header,
                       const std::vector<std::uint8_t>& plaintext,
                       std::uint64_t sequence_number,
                       bool allocate_sequence,
                       Result<std::vector<std::uint8_t>>& output);

    Status decryptImpl(std::uint16_t spi,
                       const std::vector<std::uint8_t>& frame,
                       const SecurityMode* observed_wire_mode,
                       std::vector<std::uint8_t>& plaintext);

    std::map<std::uint16_t, std::unique_ptr<SaRecord>> sa_table_;
};

} // namespace sdls
