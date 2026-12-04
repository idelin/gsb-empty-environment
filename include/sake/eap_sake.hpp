#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace sake {

using Bytes = std::vector<std::uint8_t>;

inline constexpr std::uint8_t kEapSakeType = 48;
inline constexpr std::uint8_t kSakeVersion = 2;
inline constexpr std::uint8_t kAesCbcSpi = 1;
inline constexpr std::size_t kNonceLength = 16;
inline constexpr std::size_t kMicLength = 16;
inline constexpr std::size_t kAesBlockLength = 16;

enum class EapCode : std::uint8_t {
    Request = 1,
    Response = 2,
    Success = 3,
    Failure = 4,
};

enum class SakeSubtype : std::uint8_t {
    Challenge = 1,
    Confirm = 2,
    AuthReject = 3,
    Identity = 4,
};

enum class AttributeType : std::uint8_t {
    RandS = 1,
    RandP = 2,
    MicS = 3,
    MicP = 4,
    ServerId = 5,
    PeerId = 6,
    SpiS = 7,
    SpiP = 8,
    AnyIdReq = 9,
    PermIdReq = 10,
    EncryptedData = 128,
    Iv = 129,
    Padding = 130,
    NextTemporaryId = 131,
    MskLifetime = 132,
};

enum class HashAlgorithm {
    Sha256,
    RfcSha1,
};

enum class Phase {
    Idle,
    IdentityRequested,
    IdentityResponded,
    ChallengeSent,
    ChallengeResponded,
    ConfirmSent,
    Authenticated,
    Failed,
};

enum class Status {
    Continue,
    Success,
    Failure,
    Rejected,
};

struct Attribute {
    std::uint8_t type = 0;
    Bytes value;
};

struct ParseResult;

struct SakePacket {
    EapCode code = EapCode::Request;
    std::uint8_t identifier = 0;
    std::uint8_t version = kSakeVersion;
    std::uint8_t sessionId = 0;
    SakeSubtype subtype = SakeSubtype::Challenge;
    std::vector<Attribute> attributes;

    Bytes serialize() const;
    Attribute* find(std::uint8_t type);
    const Attribute* find(std::uint8_t type) const;
    std::size_t count(std::uint8_t type) const;

    static ParseResult parse(const Bytes& packet);
};

struct ParseResult {
    bool ok = false;
    SakePacket packet;
    std::string error;

    explicit operator bool() const { return ok; }
};

struct AttributeParseResult {
    bool ok = false;
    std::vector<Attribute> attributes;
    std::string error;

    explicit operator bool() const { return ok; }
};

Bytes serializeAttributes(const std::vector<Attribute>& attributes);
AttributeParseResult parseAttributes(const Bytes& encoded);

Bytes randomBytes(std::size_t size);
bool constantTimeEqual(const Bytes& lhs, const Bytes& rhs);

Bytes sha256(const Bytes& data);
Bytes sha1(const Bytes& data);
Bytes hmacSha256(const Bytes& key, const Bytes& data);
Bytes hmacSha1(const Bytes& key, const Bytes& data);

Bytes aes128CbcEncrypt(const Bytes& key, const Bytes& iv, const Bytes& plaintext);
Bytes aes128CbcDecrypt(const Bytes& key, const Bytes& iv, const Bytes& ciphertext);

Bytes eapSakeKdf(const Bytes& key, const std::string& label,
                 const Bytes& message, std::size_t outputLength,
                 HashAlgorithm algorithm = HashAlgorithm::Sha256);

struct SakeKeys {
    Bytes smsA;
    Bytes smsB;
    Bytes tekAuth;
    Bytes tekCipher;
    Bytes msk;
    Bytes emsk;
};

SakeKeys deriveSakeKeys(const Bytes& rootSecretA, const Bytes& rootSecretB,
                        const Bytes& randS, const Bytes& randP,
                        HashAlgorithm algorithm = HashAlgorithm::Sha256);

Bytes computeSakeMic(const Bytes& tekAuth, HashAlgorithm algorithm,
                     const Bytes& randS, const Bytes& randP,
                     const Bytes& serverId, const Bytes& peerId, bool peer,
                     const SakePacket& packet);

struct SealedAttributes {
    Bytes iv;
    Bytes ciphertext;
};

SealedAttributes sealAttributes(const SakeKeys& keys,
                               const std::vector<Attribute>& attributes,
                               const Bytes& iv, HashAlgorithm algorithm);

struct OpenAttributesResult {
    bool ok = false;
    std::vector<Attribute> attributes;
    std::string error;

    explicit operator bool() const { return ok; }
};

OpenAttributesResult openAttributes(const SakeKeys& keys, const Bytes& iv,
                                    const Bytes& ciphertext,
                                    HashAlgorithm algorithm);

class TemporaryIdentityStore {
public:
    enum class ConsumeResult {
        Unknown,
        Accepted,
        AlreadyConsumed,
    };

    bool issue(const Bytes& identity);
    ConsumeResult consumeOnce(const Bytes& identity);
    bool isKnown(const Bytes& identity) const;

private:
    enum class EntryState {
        Issued,
        Consumed,
    };

    mutable std::mutex mutex_;
    std::map<std::string, EntryState> entries_;
};

struct Credentials {
    Bytes rootSecretA;
    Bytes rootSecretB;
    Bytes peerId;
    Bytes serverId;
    Bytes permanentPeerId;
    bool allowUnknownPeerId = false;
};

struct MachineOptions {
    HashAlgorithm hash = HashAlgorithm::Sha256;
    bool useEncryption = true;
    bool issueTemporaryIdentity = true;
};

struct StepResult {
    Status status = Status::Failure;
    Phase phase = Phase::Idle;
    Bytes outgoing;
    std::string error;

    bool ok() const {
        return status == Status::Continue || status == Status::Success;
    }
};

class SakeServer {
public:
    explicit SakeServer(Credentials credentials, MachineOptions options = {},
                        std::shared_ptr<TemporaryIdentityStore> temporaryIds = {});

    StepResult beginIdentity(bool requestPermanent = false,
                             const Bytes& serverId = {},
                             std::uint8_t sessionId = 0);
    StepResult beginChallenge(const Bytes& randS = {}, std::uint8_t sessionId = 0);
    StepResult process(const Bytes& packet);

    Phase phase() const { return phase_; }
    std::uint8_t sessionId() const { return sessionId_; }
    const SakeKeys& keys() const { return keys_; }
    const Bytes& peerId() const { return peerId_; }
    const Bytes& lastIssuedTemporaryId() const { return lastIssuedTemporaryId_; }
    std::shared_ptr<TemporaryIdentityStore> temporaryIdentityStore() const {
        return temporaryIds_;
    }

private:
    StepResult fail(const std::string& error);
    StepResult buildChallenge(const Bytes& randS, std::uint8_t sessionId);
    StepResult handleIdentityResponse(const SakePacket& packet);
    StepResult handleChallengeResponse(const SakePacket& packet);
    StepResult handleConfirmResponse(const SakePacket& packet);
    bool acceptPeerIdentity(const Bytes& identity, std::string* error);

    Credentials credentials_;
    MachineOptions options_;
    std::shared_ptr<TemporaryIdentityStore> temporaryIds_;
    Phase phase_ = Phase::Idle;
    std::uint8_t sessionId_ = 0;
    std::uint8_t lastSessionId_ = 0;
    std::uint8_t requestId_ = 0;
    std::uint8_t expectedRequestId_ = 0;
    Bytes serverId_;
    Bytes peerId_;
    Bytes randS_;
    Bytes randP_;
    Bytes lastIssuedTemporaryId_;
    bool identityEstablished_ = false;
    SakeKeys keys_;
};

class SakePeer {
public:
    explicit SakePeer(Credentials credentials, MachineOptions options = {},
                      const Bytes& temporaryIdentity = {});

    StepResult process(const Bytes& packet);

    Phase phase() const { return phase_; }
    std::uint8_t sessionId() const { return sessionId_; }
    const SakeKeys& keys() const { return keys_; }
    const Bytes& temporaryIdentity() const { return temporaryIdentity_; }

private:
    StepResult fail(const std::string& error);
    StepResult handleIdentityRequest(const SakePacket& packet);
    StepResult handleChallengeRequest(const SakePacket& packet);
    StepResult handleConfirmRequest(const SakePacket& packet);
    StepResult handleSuccess(const Bytes& packet);
    StepResult handleFailure(const Bytes& packet);

    Credentials credentials_;
    MachineOptions options_;
    Phase phase_ = Phase::Idle;
    std::uint8_t sessionId_ = 0;
    std::uint8_t expectedRequestId_ = 0;
    Bytes peerId_;
    Bytes serverId_;
    Bytes randS_;
    Bytes randP_;
    Bytes temporaryIdentity_;
    Bytes pendingTemporaryIdentity_;
    std::uint8_t lastCompletedSessionId_ = 0;
    bool hasCompletedSession_ = false;
    SakeKeys keys_;
};

}  // namespace sake
