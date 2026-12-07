#pragma once

#include "eap_ikev2/crypto.hpp"
#include "eap_ikev2/framing.hpp"
#include "eap_ikev2/ike.hpp"

#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace eap_ikev2 {

enum class Role {
    Server,
    Peer
};

enum class Phase : std::uint8_t {
    Idle,
    ServerWaitingSaInit,
    PeerSaInitResponseSent,
    ServerWaitingAuth,
    PeerAuthRequestVerified,
    PeerWaitingSuccess,
    ServerResultVerified,
    ServerSuccessSent,
    PeerSuccessAccepted,
    Failed
};

std::string phaseName(Phase phase);

struct SessionKeys {
    Bytes msk;
    Bytes emsk;
    Bytes sessionId;
    std::string sessionIdHex;
};

struct IkeKeySet {
    Bytes skD;
    Bytes serverToPeerIntegrity;
    Bytes peerToServerIntegrity;
    Bytes serverToPeerEncryption;
    Bytes peerToServerEncryption;
};

struct EngineConfig {
    Role role = Role::Server;
    Bytes localIdentity;
    Bytes expectedRemoteIdentity;
    Bytes serverCredential;
    Bytes peerCredential;

    std::size_t fragmentChunkBytes = 1024;
    std::uint32_t maximumMessageBytes = 1U << 20;
    std::uint32_t maximumFragmentCount = 10000;
    bool requireProtectedEapIcv = true;

    std::unique_ptr<RandomSource> randomSource;
};

struct EngineOutput {
    std::vector<Bytes> frames;
    Phase phase = Phase::Idle;
    bool completed = false;
    std::optional<SessionKeys> keys;
};

class EapIkeEngine {
public:
    explicit EapIkeEngine(EngineConfig config);

    EngineOutput start();
    EngineOutput handleFrame(const Bytes& eapFrame);

    Phase phase() const noexcept { return phase_; }
    bool failed() const noexcept { return phase_ == Phase::Failed; }
    const ErrorInfo& lastError() const noexcept { return lastError_; }
    std::optional<SessionKeys> sessionKeys() const { return sessionKeys_; }

    static SessionKeys deriveSessionKeysForTest(const IkeKeySet& keys, const Bytes& nonceInitiator,
                                                const Bytes& nonceResponder,
                                                const Bytes& identityInitiator,
                                                const Bytes& identityResponder);

private:
    EngineOutput handleFrameUnsafe(const Bytes& eapFrame);
    EngineOutput handleResultFrame(const Bytes& eapFrame);
    EngineOutput handleMethodFrame(const ParsedEapFrame& frame, const Bytes& raw);
    EngineOutput handleFragmentAck(const ParsedEapFrame& frame);
    EngineOutput acceptCompleteIke(const Bytes& ikeMessage, std::uint8_t eapIdentifier);

    EngineOutput handleSaInitRequest(const IkeMessage& message);
    EngineOutput handleSaInitResponse(const IkeMessage& message, std::uint8_t eapIdentifier);
    EngineOutput handleServerAuthRequest(const IkeMessage& message);
    EngineOutput handlePeerAuthResponse(const IkeMessage& message, std::uint8_t eapIdentifier);

    Bytes buildSaInitRequest();
    Bytes buildSaInitResponse(const IkeMessage& request);
    Bytes buildServerAuthRequest();
    Bytes buildPeerAuthResponse(const IkeMessage& serverAuthMessage,
                                const Bytes& initiatorIdentity);
    Bytes protectIkeAuthMessage(bool initiatorToResponder, std::uint8_t flags,
                                 std::uint32_t messageId,
                                 const std::vector<std::pair<std::uint8_t, Bytes>>& innerPayloads,
                                 std::uint8_t firstInnerType);

    IkeKeySet deriveIkeKeySet(const Bytes& dhShared) const;
    SessionKeys deriveSessionKeys(const Bytes& identityInitiator, const Bytes& identityResponder) const;
    Bytes computeAuthProof(bool initiator, const Bytes& identity, const Bytes& transcript) const;

    void verifyEapIcv(const ParsedEapFrame& frame, const Bytes& raw, const Bytes& key) const;
    void verifyIkeEncryptedPayload(const IkeMessage& message, const IkeKeySet& keys,
                                   bool serverToPeerDirection, Bytes& plaintext,
                                   const IkePayload*& encryptedPayload) const;
    void checkReplay(const Bytes& message);
    void markFailed(ErrorCode code, const std::string& message);
    [[noreturn]] void fail(ErrorCode code, const std::string& message);
    void ensureActive() const;

    std::uint8_t allocateRequestIdentifier();
    EngineOutput sendOutboundIke(Bytes ikeMessage, std::uint8_t code, std::uint8_t identifier,
                                 const Bytes* integrityKey);
    EngineOutput outputFrame(Bytes packet, Phase phase, bool completed = false,
                             std::optional<SessionKeys> keys = std::nullopt) const;

    EngineConfig config_;
    std::unique_ptr<RandomSource> random_;
    Phase phase_ = Phase::Idle;
    ErrorInfo lastError_;

    std::uint8_t nextRequestIdentifier_ = 1;
    std::uint8_t pendingRequestIdentifier_ = 0;
    bool hasPendingRequest_ = false;
    std::uint8_t lastPeerRequestIdentifier_ = 0;

    std::uint64_t initiatorSpi_ = 0;
    std::uint64_t responderSpi_ = 0;
    X25519KeyPair initiatorDh_;
    X25519KeyPair responderDh_;
    Bytes initiatorNonce_;
    Bytes responderNonce_;

    IkeKeySet ikeKeys_;
    bool hasIkeKeys_ = false;
    SessionKeys sessionKeys_;
    bool hasSessionKeys_ = false;

    Bytes saInitRequestRaw_;
    Bytes saInitResponseRaw_;
    Bytes serverAuthRequestRaw_;

    bool serverAuthenticated_ = false;
    bool peerResultVerified_ = false;

    FragmentReassembler inboundReassembler_;
    std::optional<EapFragmentSender> outboundSender_;
    bool outboundUsesIcv_ = false;
    Bytes outboundIntegrityKey_;

    std::unordered_set<std::string> replayHashes_;
    std::unordered_set<std::string> seenPriNonces_;
};

} // namespace eap_ikev2
