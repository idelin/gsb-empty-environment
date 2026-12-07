#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <set>

#include "dmrpsync/common.hpp"
#include "dmrpsync/emb_fragment.hpp"
#include "dmrpsync/key_registry.hpp"
#include "dmrpsync/lfsr32.hpp"
#include "dmrpsync/mi_reassembler.hpp"
#include "dmrpsync/pi_header.hpp"

namespace dmrpsync {

// One encoded 360 ms voice superframe: the per-frame MI, the AES-256-OFB
// ciphertext of the voice payload and the four EMB/LC MI fragments.
struct SuperframeFrame {
    uint32_t seq = 0;
    uint32_t mi = 0;
    Bytes cipherVoice;
    std::array<EmbFragment, MI_SHARD_COUNT> fragments{};
    std::array<Bytes, MI_SHARD_COUNT> fragmentWire{};
};

// Transmitter side of the synchronized stream. Holds the provisioned key
// registry reference and the call seed MI; every superframe is encrypted with
// AES-256-OFB keyed by the registered Key ID and an IV derived from the
// frame MI, while the MI chain advances one LFSR step per 360 ms boundary.
class DmrSender {
public:
    DmrSender(const KeyRegistry& registry, uint16_t keyId, uint32_t seedMi);

    // PI Header for the call start (carries the seed MI = MI of frame 0).
    Bytes callPiHeader() const;

    // Build a PI Header advertising an arbitrary frame MI (used when the
    // PI control block is repeated per superframe / at late-entry join).
    Bytes piHeaderForMi(uint32_t mi) const;

    // Deterministic encoding of frame `seq`; MI is LFSR^seq(seed).
    SuperframeFrame encodeAt(uint32_t seq, const Bytes& voicePlain) const;

    // Sequential encoding driven by the internal 360 ms boundary clock.
    SuperframeFrame encodeNext(const Bytes& voicePlain);

    const SuperframeMiClock& clock() const { return clock_; }
    uint16_t keyId() const { return keyId_; }
    uint32_t seedMi() const { return seedMi_; }

    // Stateless per-superframe AES-256-OFB voice transform.
    static Bytes cryptVoice(const Bytes& key, uint32_t mi,
                            const Bytes& voice);

private:
    SuperframeFrame buildFrame(uint32_t seq, uint32_t mi,
                               const Bytes& voicePlain) const;

    const KeyRegistry& registry_;
    uint16_t keyId_;
    uint32_t seedMi_;
    SuperframeMiClock clock_;
};

// Receiver-side synchronization and policy engine.
//
// Ingestion paths:
//   * ingestPi()     - parse + verify a PI Header (CRC, Algorithm ID 0x25,
//                      registered Key ID) and bind the decryption key.
//   * ingestEmbRaw() - parse an EMB/LC fragment, reassemble MI shards and run
//                      the Late-Entry acquisition / LFSR evolution state
//                      machine once a complete shard set is available.
//
// The first complete MI set anchors the chain (Late Entry). Every later set
// must equal advanceN(lastMi, seqDelta); stalls, replays and divergences are
// rejected with distinct error codes.
class DmrSyncReceiver {
public:
    explicit DmrSyncReceiver(const KeyRegistry& registry,
                             uint8_t requiredAlgorithm = ALG_AES256);

    void reset();

    // PI Header ingestion (raw 12-octet wire form).
    Status ingestPi(const uint8_t* bytes, size_t length);
    Status ingestPi(const PiHeader& header);

    // EMB/LC fragment ingestion (raw 9-octet wire form). When a complete MI
    // set is reassembled and accepted, `recoveredMi` is set and `acquired`
    // is true for the first anchor (Late Entry acquisition).
    Status ingestEmbRaw(const uint8_t* bytes, size_t length,
                        uint32_t* recoveredMi = nullptr,
                        bool* acquired = nullptr);
    Status ingestFragment(const EmbFragment& fragment,
                          uint32_t* recoveredMi = nullptr,
                          bool* acquired = nullptr);

    // Decrypt a voice superframe using the registered key and the supplied
    // (already authenticated) frame MI.
    Status decryptVoice(uint32_t mi, const uint8_t* cipher, size_t length,
                        Bytes& plain) const;
    Status decryptLatest(const Bytes& cipher, Bytes& plain) const;

    bool piAccepted() const { return piAccepted_; }
    bool synchronized() const { return anchored_; }
    bool acquiredViaLateEntry() const { return acquired_; }
    uint32_t lastAcceptedMi() const { return lastMi_; }
    uint32_t lastSeq() const { return lastSeq_; }
    uint16_t acceptedKeyId() const { return pi_.keyId; }
    const Status& lastStatus() const { return lastStatus_; }

private:
    Status handleCandidate(uint32_t seq, uint32_t mi, bool& acquired);

    const KeyRegistry& registry_;
    uint8_t requiredAlgorithm_;
    MiReassembler reassembler_;

    bool piAccepted_ = false;
    PiHeader pi_{};

    bool pendingPiMi_ = false;
    uint32_t pendingPiMiValue_ = 0;

    bool anchored_ = false;
    bool acquired_ = false;
    uint32_t lastSeq_ = 0;
    uint32_t lastMi_ = 0;
    std::set<uint32_t> seenMi_;

    Status lastStatus_;
};

} // namespace dmrpsync
