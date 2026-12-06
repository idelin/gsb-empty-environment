#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace scp03 {

using Bytes = std::vector<std::uint8_t>;
using Block = std::array<std::uint8_t, 16>;
using Cmac = std::array<std::uint8_t, 8>;

inline constexpr std::size_t kAesBlockSize = 16;
inline constexpr std::size_t kAesKeySize = 16;
inline constexpr std::size_t kChallengeSize = 8;
inline constexpr std::size_t kCryptogramSize = 8;
inline constexpr std::size_t kCmacSize = 8;
inline constexpr std::size_t kSequenceCounterSize = 3;
inline constexpr std::size_t kKeyDiversificationDataSize = 10;
inline constexpr std::size_t kInitializeUpdateDataSize = 29;
inline constexpr std::size_t kInitializeUpdateWithCounterDataSize = 32;

inline constexpr std::uint8_t kScp03Identifier = 0x03;

inline constexpr std::uint8_t kSecurityCmac = 0x01;
inline constexpr std::uint8_t kSecurityCDec = 0x02;
inline constexpr std::uint8_t kSecurityRmac = 0x10;
inline constexpr std::uint8_t kSecurityRenc = 0x20;
inline constexpr std::uint8_t kSecurityMask =
    kSecurityCmac | kSecurityCDec | kSecurityRmac | kSecurityRenc;

inline constexpr std::uint8_t kKdfCardCryptogram = 0x00;
inline constexpr std::uint8_t kKdfHostCryptogram = 0x01;
inline constexpr std::uint8_t kKdfSEnc = 0x04;
inline constexpr std::uint8_t kKdfSMac = 0x06;
inline constexpr std::uint8_t kKdfSRmac = 0x07;

enum class ErrorCode : std::uint8_t {
    None = 0,
    InvalidArgument,
    InvalidResponseLength,
    UnexpectedStatusWord,
    InvalidApdu,
    UnsupportedScp,
    InvalidKeyInformation,
    KeyVersionMismatch,
    CardCryptogramMismatch,
    SecurityLevelInvalid,
    SecurityLevelDowngrade,
    SequenceCounterMissing,
    ReplayDetected,
    NotAuthenticated,
    InvalidCommandMac,
    NotAwaitingInitializeUpdate,
    NotAwaitingExternalAuthenticate,
    ExternalAuthenticateFailed,
    KdfFailure
};

class Status {
public:
    Status() noexcept = default;
    Status(ErrorCode code, std::string message);

    bool ok() const noexcept;
    explicit operator bool() const noexcept;
    ErrorCode code() const noexcept;
    const std::string& message() const noexcept;

    static Status success() noexcept;
    static Status failure(ErrorCode code, std::string message);

private:
    ErrorCode code_ = ErrorCode::None;
    std::string message_;
};

const char* errorCodeName(ErrorCode code) noexcept;

bool constantTimeEqual(const std::uint8_t* lhs,
                       const std::uint8_t* rhs,
                       std::size_t size) noexcept;

// FIPS-197 AES-128 block encryption.
Block aes128EncryptBlock(const Block& key, const Block& plaintext);

// NIST SP 800-38B AES-CMAC over an arbitrary byte string.
Block aesCmac(const Block& key, const Bytes& message);

// SCP03's NIST SP 800-108 counter-mode AES-CMAC KDF profile:
//   PRF(K, counter[1] || label[1] || 0x00 || context || L[2])
Status scp03Kdf(const Block& key,
                std::uint8_t label,
                const Bytes& context,
                std::size_t outputBits,
                Bytes& output);

Status deriveSessionKeys(const Block& staticEncKey,
                         const Block& staticMacKey,
                         const std::array<std::uint8_t, kChallengeSize>& hostChallenge,
                         const std::array<std::uint8_t, kChallengeSize>& cardChallenge,
                         Block& sEnc,
                         Block& sMac,
                         Block& sRmac);

Status deriveCardCryptogram(const Block& sMac,
                            const std::array<std::uint8_t, kChallengeSize>& hostChallenge,
                            const std::array<std::uint8_t, kChallengeSize>& cardChallenge,
                            Cmac& cryptogram);

Status deriveHostCryptogram(const Block& sMac,
                            const std::array<std::uint8_t, kChallengeSize>& hostChallenge,
                            const std::array<std::uint8_t, kChallengeSize>& cardChallenge,
                            Cmac& cryptogram);

struct InitializeUpdateResponse {
    std::array<std::uint8_t, kKeyDiversificationDataSize> keyDiversificationData{};
    std::uint8_t keyVersion = 0;
    std::uint8_t scpIdentifier = 0;
    std::uint8_t scpParameterI = 0;
    std::array<std::uint8_t, kChallengeSize> cardChallenge{};
    std::array<std::uint8_t, kCryptogramSize> cardCryptogram{};
    std::array<std::uint8_t, kSequenceCounterSize> sequenceCounter{};
    bool hasSequenceCounter = false;
};

Bytes encodeInitializeUpdateCommand(
    std::uint8_t keyVersion,
    const std::array<std::uint8_t, kChallengeSize>& hostChallenge);

Status decodeInitializeUpdateResponse(const Bytes& responseApdu,
                                      InitializeUpdateResponse& response);

struct ExternalAuthenticateCommand {
    std::uint8_t securityLevel = 0;
    std::array<std::uint8_t, kCryptogramSize> hostCryptogram{};
    Cmac commandMac{};
};

Bytes encodeExternalAuthenticateCommand(const ExternalAuthenticateCommand& command);

Status decodeExternalAuthenticateCommand(const Bytes& commandApdu,
                                         ExternalAuthenticateCommand& command);

Status computeCommandMac(const Block& sMac,
                         const Block& chainingValue,
                         const std::uint8_t header[4],
                         std::uint8_t lc,
                         const Bytes& dataWithoutMac,
                         Cmac& commandMac,
                         Block& nextChainingValue);

Status verifyCommandMac(const Block& sMac,
                        const Block& chainingValue,
                        const std::uint8_t header[4],
                        std::uint8_t lc,
                        const Bytes& dataWithoutMac,
                        const Cmac& receivedMac,
                        Block& nextChainingValue);

struct ChannelConfig {
    Block staticEncKey{};
    Block staticMacKey{};
    std::uint8_t expectedKeyVersion = 0x01;
    std::uint8_t securityLevel = kSecurityCmac | kSecurityCDec | kSecurityRmac | kSecurityRenc;
    std::uint8_t minimumSecurityLevel = kSecurityCmac | kSecurityCDec | kSecurityRmac | kSecurityRenc;
    bool requireSequenceCounter = false;
};

class SecureChannel {
public:
    explicit SecureChannel(ChannelConfig config = {});

    const ChannelConfig& config() const noexcept;
    Status setConfig(const ChannelConfig& config);

    Status beginSession(const std::array<std::uint8_t, kChallengeSize>& hostChallenge,
                        Bytes& initializeUpdateCommand);

    Status processInitializeUpdateResponse(const Bytes& responseApdu,
                                           Bytes& externalAuthenticateCommand);

    Status confirmExternalAuthenticate(const Bytes& responseApdu);

    Status wrapCommand(const Bytes& commandApdu, Bytes& protectedCommandApdu);

    bool isAuthenticated() const noexcept;

    void reset() noexcept;

    Status setLastSequenceCounter(
        const std::array<std::uint8_t, kSequenceCounterSize>& counter) noexcept;
    void clearLastSequenceCounter() noexcept;
    bool hasLastSequenceCounter() const noexcept;
    const std::array<std::uint8_t, kSequenceCounterSize>& lastSequenceCounter() const noexcept;

    const Block& sEnc() const noexcept;
    const Block& sMac() const noexcept;
    const Block& sRmac() const noexcept;
    const Cmac& lastCommandMac() const noexcept;
    const Block& commandMacChainingValue() const noexcept;
    std::uint8_t negotiatedSecurityLevel() const noexcept;

private:
    enum class State : std::uint8_t {
        Idle,
        AwaitingInitializeUpdateResponse,
        AwaitingExternalAuthenticateResponse,
        Authenticated
    };

    Status fail(ErrorCode code, std::string message);
    void clearSessionState() noexcept;
    Status validateSecurityLevel(std::uint8_t level) const;

    ChannelConfig config_;
    State state_ = State::Idle;
    Block staticEncKey_{};
    Block staticMacKey_{};
    std::array<std::uint8_t, kChallengeSize> hostChallenge_{};
    std::array<std::uint8_t, kChallengeSize> cardChallenge_{};
    Block sEnc_{};
    Block sMac_{};
    Block sRmac_{};
    Cmac hostCryptogram_{};
    ExternalAuthenticateCommand externalAuthenticate_{};
    Block commandMacChain_{};
    Cmac lastCommandMac_{};
    std::uint64_t commandEncryptionCounter_ = 1;
    std::uint8_t negotiatedSecurityLevel_ = 0;

    bool havePendingSequenceCounter_ = false;
    std::array<std::uint8_t, kSequenceCounterSize> pendingSequenceCounter_{};
    bool hasLastSequenceCounter_ = false;
    std::array<std::uint8_t, kSequenceCounterSize> lastSequenceCounter_{};
};

} // namespace scp03
