#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include "knxsecure/ccm.hpp"
#include "knxsecure/errors.hpp"
#include "knxsecure/frame.hpp"
#include "knxsecure/key_store.hpp"
#include "knxsecure/security.hpp"
#include "knxsecure/types.hpp"

namespace knxsecure {

/// A KNX Data Secure endpoint with replay protection and the challenge-based
/// S-A_Sync_Req / S-A_Sync_Res resynchronisation state machine.
///
/// Replay state is maintained per (source individual address, key slot).  The
/// sequence number of an accepted S-A_Data frame also advances the 48-bit
/// high-water mark.  Sync requests never advance or lower it.  A sync response
/// can only move it after a locally generated random challenge was echoed and
/// the MAC verified.
class SecureEndpoint {
public:
    using Clock = std::chrono::steady_clock;
    using RandomFn = std::function<void(std::uint8_t*, std::size_t)>;

    struct Options {
        std::uint16_t localAddress = 0xFFFF;
        std::uint64_t initialSendSequence = 1;
        std::uint64_t initialReceiveSequence = 1;
        bool autoSyncOnRollback = false;
        std::chrono::milliseconds syncChallengeTtl{5000};
    };

    struct DataRequest {
        std::uint16_t destination = 0;
        DestinationType destinationType = DestinationType::Individual;
        SecurityControlField scf;
        std::uint8_t keySlot = 0;
        std::uint8_t control1 = 0x34;
        std::uint8_t hopCount = 6;
        std::uint8_t extendedFrameFormat = 0;
        std::uint8_t tpci = 0x03;
        std::vector<std::uint8_t> plainApdu;
    };

    struct EncodeResult {
        Error error = Error::Ok;
        std::vector<std::uint8_t> frame;
        std::uint64_t sequence = 0;
    };

    struct DecodeResult {
        Error error = Error::Ok;
        SecurityService service = SecurityService::Data;
        SecurityControlField scf;
        std::uint16_t source = 0;
        std::uint16_t destination = 0;
        DestinationType destinationType = DestinationType::Individual;
        std::uint8_t control1 = 0;
        std::uint8_t control2 = 0;
        std::uint8_t tpci = 0x03;
        std::uint64_t sequence = 0;
        std::vector<std::uint8_t> plaintext;
        std::optional<std::vector<std::uint8_t>> reply;
        bool resynchronized = false;
        bool sequenceAdvanced = false;

        bool ok() const { return error == Error::Ok; }
    };

    struct SyncRequestResult {
        Error error = Error::Ok;
        std::vector<std::uint8_t> frame;
        std::uint64_t challenge = 0;
        std::uint64_t sequence = 0;
    };

    explicit SecureEndpoint(Options options, RandomFn random = {});

    Options options() const { return options_; }
    KeyStore& keys() { return keys_; }
    const KeyStore& keys() const { return keys_; }

    /// Build and secure an S-A_Data frame.  The sequence number is consumed
    /// only on success.
    EncodeResult encodeData(const DataRequest& request);

    /// Parse and authenticate a complete TP1 extended frame.
    DecodeResult receiveFrame(const std::vector<std::uint8_t>& frame,
                              std::uint8_t keySlot = 0);

    /// Parse and authenticate a frame already decoded by a host/cEMI adapter.
    DecodeResult receiveExtendedFrame(const ExtendedFrame& frame,
                                      std::uint8_t keySlot = 0);

    /// Start a challenge exchange with a peer or group.  For group requests
    /// the challenge is not bound to one responder; the first authentic
    /// response carrying the exact echoed challenge consumes it.
    SyncRequestResult requestSync(std::uint16_t destination,
                                  DestinationType destinationType,
                                  std::uint8_t keySlot,
                                  bool toolAccess = false);

    std::uint64_t nextSendSequence(std::uint8_t keySlot) const;
    std::optional<std::uint64_t> lastAcceptedSequence(std::uint16_t source,
                                                      std::uint8_t keySlot) const;

private:
    struct ReceiveState {
        std::uint64_t expected = 1;
        std::uint64_t lastAccepted = 0;
        bool hasLastAccepted = false;
    };

    struct SyncKey {
        std::uint16_t remote = 0;
        std::uint16_t destination = 0;
        DestinationType destinationType = DestinationType::Individual;
        std::uint8_t keySlot = 0;
        bool wildcardRemote = false;

        bool operator<(const SyncKey& other) const;
    };

    struct ChallengeState {
        std::array<std::uint8_t, kSequenceBytes> challenge{};
        Clock::time_point expires{};
        bool used = false;
        bool hasValue = false;
    };

    EncodeResult buildSecureFrame(std::uint16_t destination,
                                  DestinationType destinationType,
                                  const SecurityControlField& scf,
                                  std::uint8_t keySlot,
                                  std::uint8_t control1,
                                  std::uint8_t hopCount,
                                  std::uint8_t extendedFrameFormat,
                                  std::uint8_t tpci,
                                  const std::vector<std::uint8_t>& plaintext,
                                  const Key* explicitKey = nullptr);

    const Key* selectSendKey(const SecurityControlField& scf,
                             std::uint16_t destination,
                             DestinationType destinationType,
                             std::uint8_t keySlot) const;
    const Key* selectReceiveKey(const SecurityControlField& scf,
                                std::uint16_t source,
                                std::uint16_t destination,
                                DestinationType destinationType,
                                std::uint8_t keySlot) const;

    DecodeResult receiveData(const ExtendedFrame& frame, const SecureApdu& apdu,
                             const Key& key, std::uint8_t keySlot,
                             std::vector<std::uint8_t>&& plaintext);
    DecodeResult receiveSyncRequest(const ExtendedFrame& frame, const SecureApdu& apdu,
                                    const Key& key, std::uint8_t keySlot,
                                    std::vector<std::uint8_t>&& plaintext);
    DecodeResult receiveSyncResponse(const ExtendedFrame& frame, const SecureApdu& apdu,
                                     const Key& key, std::uint8_t keySlot,
                                     std::vector<std::uint8_t>&& plaintext);

    void fillRandom(std::uint8_t* out, std::size_t length);
    static bool challengeEqual(const std::array<std::uint8_t, kSequenceBytes>& a,
                               const std::array<std::uint8_t, kSequenceBytes>& b);

    Options options_;
    RandomFn random_;
    KeyStore keys_;
    std::map<std::uint8_t, std::uint64_t> nextSend_;
    std::map<std::pair<std::uint16_t, std::uint8_t>, ReceiveState> receiveState_;
    std::map<SyncKey, ChallengeState> outgoingChallenges_;
    std::map<SyncKey, ChallengeState> incomingChallenges_;
};

}  // namespace knxsecure
