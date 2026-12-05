#pragma once

#include "rplsec/codec.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

namespace rplsec {

struct SecurityPolicy {
    bool secureRequired = true;
    SecurityLevel minimumLevel = SecurityLevel::EncMac64;
    bool requireConfidentiality = false;
    std::uint8_t allowedKeyModes = 0x0F;
    std::uint16_t minimumRank = 256;
    std::uint16_t maximumRank = 0xFFFE;
    bool enforceLollipopVersion = true;
};

struct SecurityStats {
    std::uint64_t received = 0;
    std::uint64_t accepted = 0;
    std::uint64_t rejected = 0;
    std::uint64_t authenticationFailures = 0;
    std::uint64_t replayDrops = 0;
    std::uint64_t downgradeDrops = 0;
    std::uint64_t rekeyEvents = 0;
    std::array<std::uint64_t, static_cast<std::size_t>(ErrorCode::Count)>
        byReason{};
};

struct ReceiveOutcome {
    ErrorCode error = ErrorCode::Ok;
    bool accepted = false;
    bool authenticated = false;
    bool replayRejected = false;
    bool needsCcResync = false;
    bool ccReset = false;
    bool ccRequestSeen = false;
    bool rekeyRequired = false;
    RplControlMessage message;
};

class RplSecurityEngine {
public:
    using NonceGenerator = std::function<CcNonce()>;

    RplSecurityEngine();

    void setDefaultPolicy(const SecurityPolicy& policy);
    void setInstancePolicy(std::uint8_t instanceId,
                           const SecurityPolicy& policy);

    bool registerKey(const SourceId& source, std::uint8_t keyIndex,
                     const Aes128Key& key, ErrorCode& error);
    bool rotateKey(const SourceId& source, std::uint8_t keyIndex,
                   const Aes128Key& key, ErrorCode& error);
    bool revokeKey(const SourceId& source, std::uint8_t keyIndex,
                   ErrorCode& error);
    bool eraseKey(const SourceId& source, std::uint8_t keyIndex);

    bool rekeyRequired(const SourceId& source,
                       std::uint8_t keyIndex) const;
    void clearRekeyRequired(const SourceId& source, std::uint8_t keyIndex);

    void setNonceGenerator(NonceGenerator generator);

    // message.security.counter must be supplied by the caller. A counter of
    // 0xFFFFFFFF is rejected and marks the key for rotation.
    bool seal(RplControlMessage message, const SourceId& localSource,
              const SourceId& peer, std::uint8_t keyIndex,
              std::vector<std::uint8_t>& packet, ErrorCode& error);

    bool makeCcRequest(const SourceId& localSource, const SourceId& peer,
                       std::uint8_t keyIndex, SecurityLevel level,
                       std::uint32_t counter,
                       std::vector<std::uint8_t>& packet, CcNonce& nonce,
                       ErrorCode& error);

    bool makeCcResponse(const SourceId& localSource, const SourceId& peer,
                        std::uint8_t keyIndex, SecurityLevel level,
                        std::uint32_t counter, const CcNonce& requestNonce,
                        std::vector<std::uint8_t>& packet,
                        ErrorCode& error);

    ReceiveOutcome receive(const SourceId& peer,
                           const std::uint8_t* data, std::size_t length);

    ReceiveOutcome receive(const SourceId& peer,
                           const std::vector<std::uint8_t>& packet) {
        return receive(peer, packet.data(), packet.size());
    }

    const SecurityStats& stats() const noexcept {
        return stats_;
    }

    void resetStats() noexcept {
        stats_ = SecurityStats{};
    }

    std::uint32_t highestAuthenticatedCounter(
        const SourceId& source, std::uint8_t keyIndex) const;

private:
    struct KeyId {
        SourceId source{};
        std::uint8_t keyIndex = 0;

        bool operator<(const KeyId& other) const {
            if (source != other.source) {
                return source < other.source;
            }
            return keyIndex < other.keyIndex;
        }

        bool operator==(const KeyId& other) const {
            return source == other.source && keyIndex == other.keyIndex;
        }
    };

    struct KeyEntry {
        Aes128Key key{};
        bool revoked = false;
        bool rekeyRequired = false;
    };

    struct ReplayWindow {
        bool initialized = false;
        std::uint32_t highest = 0;
        std::uint64_t seen = 0;

        bool checkAndAdvance(std::uint32_t counter);
        void reset(std::uint32_t counter);
    };

    struct PendingCc {
        bool active = false;
        CcNonce nonce{};
    };

    struct DodagVersionKey {
        std::uint8_t instanceId = 0;
        DodagId dodagId{};

        bool operator<(const DodagVersionKey& other) const {
            if (instanceId != other.instanceId) {
                return instanceId < other.instanceId;
            }
            return dodagId < other.dodagId;
        }
    };

    void recordRejection(ReceiveOutcome& outcome, ErrorCode error);
    const SecurityPolicy& policyFor(const RplControlMessage& message) const;
    bool checkSecurityPolicy(const RplControlMessage& message,
                             ErrorCode& error) const;
    bool checkDio(ReceiveOutcome& outcome);
    ReceiveOutcome receiveUnsecure(const std::uint8_t* data,
                                   std::size_t length);
    bool keyFor(const SourceId& peer, std::uint8_t keyIndex, KeyEntry*& entry,
                ErrorCode& error);
    CcNonce nextNonce();

    SecurityPolicy defaultPolicy_;
    std::map<std::uint8_t, SecurityPolicy> policies_;
    std::map<KeyId, KeyEntry> keys_;
    std::map<KeyId, ReplayWindow> replay_;
    std::map<KeyId, PendingCc> pendingCc_;
    std::map<DodagVersionKey, std::uint8_t> versions_;
    SecurityStats stats_;
    NonceGenerator nonceGenerator_;
};

} // namespace rplsec
