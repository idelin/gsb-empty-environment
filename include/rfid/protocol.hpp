#pragma once

#include "rfid/aes128.hpp"
#include "rfid/bit_stream.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace rfid::auth {

inline constexpr std::uint8_t kCsiAes128 = 0x00;

// Task-mandated Crypto Suite 0 domain constants.  The TAM constant is shared
// by TAM1 and TAM2; the packet Profile/context bytes separate those domains.
inline constexpr std::uint16_t kCTam = 0x96C5U;
inline constexpr std::uint16_t kCMam1 = 0x1D4AU;
inline constexpr std::uint16_t kCMam2 = 0x82B5U;

inline constexpr std::size_t kChallengeBits = 80;
inline constexpr std::size_t kChallengeBytes = 10;
inline constexpr std::size_t kBlockBytes = 16;
inline constexpr std::size_t kHeaderBits = 207;
inline constexpr std::size_t kHeaderBytes = 26;

using Challenge80 = std::array<std::uint8_t, kChallengeBytes>;
using Key128 = rfid::aes::AesKey;
using Block128 = rfid::aes::AesBlock;
using Bytes = std::vector<std::uint8_t>;

enum class Error : std::uint8_t {
    Ok = 0,
    InvalidArgument,
    TruncatedFrame,
    InvalidCsi,
    UnsupportedProfile,
    InvalidStep,
    UnknownKeyId,
    KeyLocked,
    ReplayDetected,
    ChallengeMismatch,
    StateConflict,
    TokenInvalid,
    CrossProfileReflection,
    ProfileDowngrade,
    ProtectionDowngrade,
    MemoryDescriptorMismatch,
    MemoryOutOfRange,
    MemoryVerificationFailed,
    RelayDelay,
    FrameTooLarge,
};

struct Status {
    Error code = Error::Ok;
    std::string message;

    bool ok() const { return code == Error::Ok; }
};

Status makeStatus(Error code, std::string message);
const char* errorName(Error code);

enum class Profile : std::uint8_t {
    Tam1 = 0,
    Tam2 = 1,
    Mam1 = 2,
    Mam2 = 3,
};

enum class Step : std::uint8_t {
    First = 0,
    Second = 1,
};

// Two-bit ProtMode carried by the air-interface packet.  The protected TAM2
// path requires AesCbc; Plain is the downgrade attack rejected by the engine.
enum class ProtectionMode : std::uint8_t {
    Plain = 0,
    AesCbc = 1,
    CbcAndCmac = 2,
    Reserved = 3,
};

enum class TokenRole : std::uint8_t {
    TagProof = 0x1,
    InterrogatorProof = 0x2,
    TagAcknowledgement = 0x3,
    ChainIvBinding = 0xF,
};

struct MemoryDescriptor {
    std::uint8_t area = 0;       // 2-bit ISO 18000-63 memory area selector
    std::uint16_t offsetBlocks = 0;  // 16-bit offset in 128-bit blocks
    std::uint8_t blockCount = 0;     // 8-bit number of 128-bit blocks

    bool operator==(const MemoryDescriptor& other) const {
        return area == other.area && offsetBlocks == other.offsetBlocks &&
               blockCount == other.blockCount;
    }
};

// Unified bit-packed Authenticate command / Crypto-Response payload.  The wire
// layout is MSB-first and is documented in README.md.
struct AuthMessage {
    std::uint8_t csi = kCsiAes128;
    Step step = Step::First;
    Profile profile = Profile::Tam1;
    std::uint8_t keyId = 0;
    Challenge80 iChallenge{};
    Challenge80 tChallenge{};
    ProtectionMode protection = ProtectionMode::Plain;
    MemoryDescriptor memory{};

    // 16-bit tag/interrogator random value embedded in the 128-bit token.
    // It is also retained in decoded protocol objects for diagnostics.
    std::uint16_t trnd = 0;

    Block128 authenticator{};
    Bytes protectedData;
};

using AuthenticateCommand = AuthMessage;
using CryptoResponse = AuthMessage;

Bytes encodeAuthenticateCommand(const AuthMessage& message);
Status decodeAuthenticateCommand(const Bytes& wire, AuthMessage& output);
Bytes encodeCryptoResponse(const AuthMessage& message);
Status decodeCryptoResponse(const Bytes& wire, AuthMessage& output);

class RandomSource {
public:
    virtual ~RandomSource() = default;
    virtual void fillBytes(std::uint8_t* output, std::size_t length) = 0;

    std::uint64_t nextU64();
    Challenge80 nextChallenge80();
    std::uint16_t nextTrnd16();
};

class SystemRandom final : public RandomSource {
public:
    SystemRandom();
    void fillBytes(std::uint8_t* output, std::size_t length) override;

private:
    std::uint64_t state_;
};

class SequenceRandom final : public RandomSource {
public:
    explicit SequenceRandom(std::uint64_t seed = 0x123456789abcdef0ULL);
    void fillBytes(std::uint8_t* output, std::size_t length) override;
    void reset(std::uint64_t seed);

private:
    std::uint64_t state_;
};

class Clock {
public:
    virtual ~Clock() = default;
    virtual std::uint64_t nowMs() const = 0;
};

class SystemClock final : public Clock {
public:
    std::uint64_t nowMs() const override;
};

class ManualClock final : public Clock {
public:
    explicit ManualClock(std::uint64_t nowMs = 0);
    std::uint64_t nowMs() const override;
    void advance(std::uint64_t deltaMs);
    void set(std::uint64_t nowMs);

private:
    std::uint64_t nowMs_;
};

class ReplayGuard {
public:
    // Returns false when the challenge was already issued or consumed.
    bool noteIssued(const Challenge80& challenge);
    void markConsumed(const Challenge80& challenge);
    bool isConsumed(const Challenge80& challenge) const;
    bool wasIssued(const Challenge80& challenge) const;
    void clear();
    std::size_t issuedCount() const;

private:
    std::set<Challenge80> issued_;
    std::set<Challenge80> consumed_;
};

struct FailureState {
    std::uint32_t consecutiveFailures = 0;
    std::uint64_t lockedUntilMs = 0;
    bool locked = false;
};

class FailureTracker {
public:
    FailureTracker(std::uint32_t maxConsecutiveFailures = 5,
                   std::uint64_t keyLockoutMs = 30000);

    bool isLocked(std::uint8_t keyId, std::uint64_t nowMs) const;
    void recordFailure(std::uint8_t keyId, std::uint64_t nowMs);
    void recordSuccess(std::uint8_t keyId);
    void resetKey(std::uint8_t keyId);
    std::uint32_t failureCount(std::uint8_t keyId) const;
    const FailureState& state(std::uint8_t keyId) const;

private:
    std::uint32_t maxFailures_;
    std::uint64_t lockoutMs_;
    mutable std::map<std::uint8_t, FailureState> states_;
};

struct KeyProfile {
    Key128 key{};
    std::map<std::uint16_t, Block128> protectedBlocks;
};

class KeyStore {
public:
    void putKey(std::uint8_t keyId, const Key128& key);
    bool findKey(std::uint8_t keyId, Key128& keyOut) const;
    void setProtectedBlock(std::uint8_t keyId, std::uint16_t blockOffset,
                          const Block128& block);
    const std::map<std::uint16_t, Block128>* protectedBlocks(
        std::uint8_t keyId) const;
    bool containsKey(std::uint8_t keyId) const;

private:
    std::map<std::uint8_t, KeyProfile> profiles_;
};

std::uint16_t constantForProfile(Profile profile);
std::uint8_t domainContext(Profile profile, TokenRole role);
Block128 buildDomainBlock(Profile profile, std::uint16_t trnd,
                          const Challenge80& challenge, std::uint8_t keyId,
                          std::uint8_t context);
Status sealDomainToken(const Key128& key, Profile profile, std::uint16_t trnd,
                       const Challenge80& challenge, std::uint8_t keyId,
                       TokenRole role, Block128& token);
struct TokenClaim {
    std::uint16_t constant = 0;
    std::uint16_t trnd = 0;
    Challenge80 challenge{};
    std::uint8_t keyId = 0;
    std::uint8_t context = 0;
};
Status inspectDomainToken(const Key128& key, const Block128& token,
                          TokenClaim& claim);
Status verifyDomainToken(const Key128& key, const Block128& token,
                         Profile expectedProfile, TokenRole expectedRole,
                         const Challenge80& expectedChallenge,
                         std::uint8_t expectedKeyId, std::uint16_t& trndOut);
Block128 deriveChainIv(const Key128& key, Profile profile, std::uint16_t trnd,
                       const Challenge80& challenge, std::uint8_t keyId);
Bytes customCbcEncrypt(const Key128& key, const Bytes& plaintext,
                       Profile profile, std::uint16_t trnd,
                       const Challenge80& challenge, std::uint8_t keyId);
Status customCbcDecrypt(const Key128& key, const Bytes& ciphertext,
                        Profile profile, std::uint16_t trnd,
                        const Challenge80& challenge, std::uint8_t keyId,
                        Bytes& plaintext);

struct EngineConfig {
    std::uint32_t maxConsecutiveFailures = 5;
    std::uint64_t keyLockoutMs = 30000;
    std::uint64_t responseTimeoutMs = 250;
    std::size_t maxMemoryBlocks = 32;
};

enum class SessionPhase : std::uint8_t {
    New,
    AwaitFirstResponse,
    Mam1Verified,
    AwaitSecondResponse,
    Complete,
    Failed,
};

struct AuthSession {
    SessionPhase phase = SessionPhase::New;
    Profile profile = Profile::Tam1;
    std::uint8_t keyId = 0;
    Step step = Step::First;
    Challenge80 iChallenge{};
    Challenge80 tChallenge{};
    std::uint16_t tagTrnd = 0;
    std::uint16_t readerTrnd = 0;
    MemoryDescriptor memory{};
    std::uint64_t issuedAtMs = 0;
    Bytes decryptedMemory;
};

struct VerificationReport {
    bool tagAuthenticated = false;
    bool interrogatorAuthenticated = false;
    bool mutualAuthenticated = false;
    std::uint16_t tagTrnd = 0;
    Bytes protectedMemory;
};

// Reader/interrogator-side authentication engine.  One instance owns the key
// table, replay cache, failure lockout and injectable time/random sources.
class ReaderAuthEngine {
public:
    ReaderAuthEngine(EngineConfig config, RandomSource& random, Clock& clock);

    KeyStore& keyStore() { return keyStore_; }
    const KeyStore& keyStore() const { return keyStore_; }
    ReplayGuard& replayGuard() { return replay_; }
    FailureTracker& failureTracker() { return failures_; }
    const EngineConfig& config() const { return config_; }

    Status startSession(AuthSession& session, Bytes& commandWire,
                        Profile profile, std::uint8_t keyId,
                        const MemoryDescriptor& memory = {},
                        const Challenge80* forcedChallenge = nullptr);

    Status handleResponseWire(AuthSession& session, const Bytes& responseWire,
                              VerificationReport& report);
    Status handleResponse(AuthSession& session,
                          const CryptoResponse& response,
                          VerificationReport& report);

    Status buildMutualSecondCommand(AuthSession& session, Bytes& commandWire);

    void resetKeyFailures(std::uint8_t keyId);

private:
    Status failAuthentication(AuthSession& session, Error code,
                              const std::string& message);
    Status checkTiming(const AuthSession& session) const;
    Status verifyFirstResponse(AuthSession& session,
                               const CryptoResponse& response,
                               VerificationReport& report);
    Status verifyTam2Memory(AuthSession& session,
                            const CryptoResponse& response,
                            std::uint16_t trnd,
                            VerificationReport& report);
    Status verifyMutualSecondResponse(AuthSession& session,
                                      const CryptoResponse& response,
                                      VerificationReport& report);

    EngineConfig config_;
    RandomSource& random_;
    Clock& clock_;
    KeyStore keyStore_;
    ReplayGuard replay_;
    FailureTracker failures_;
};

}  // namespace rfid::auth
