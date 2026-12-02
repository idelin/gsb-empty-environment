#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "spdmv/algorithms.hpp"
#include "spdmv/capabilities.hpp"
#include "spdmv/hash.hpp"
#include "spdmv/messages.hpp"
#include "spdmv/transcript.hpp"

namespace spdmv {

// Injected asymmetric signature verification.  `digest` is the exact
// transcript/TH digest that the device signature was produced over (the
// library has already performed the incremental hash and the 64-byte TH
// context framing).  An embedder wires this to its BaseAsym crypto stack
// (ECDSA/RSA-PSS/...); the shipped tests use a deterministic HMAC test double.
using SignatureVerifier =
    std::function<bool(const std::string& scheme, const Bytes& digest,
                       const Bytes& signature)>;

// Injected MAC verification for FINISH_RSP ResponderVerifyData.
using MacVerifier =
    std::function<bool(const Bytes& th2Digest, const Bytes& verifyData)>;

// Protocol phase of the verifier-side state machine.  Transitions are strict:
// a response is accepted only in the phase waiting for it, and every response
// code is accepted at most once (replay of an old phase is rejected).
enum class Phase {
    Idle,
    AwaitingVersion,
    VersionReceived,
    AwaitingCapabilities,
    CapabilitiesReceived,
    AwaitingAlgorithms,
    AlgorithmsReceived,
    AwaitingMeasurements,
    MeasurementsReceived,
    AwaitingKeyExchange,
    KeyExchangeRspReceived,
    AwaitingFinish,
    Established,
    Failed,
};

const char* phaseName(Phase phase);

struct VerifierConfig {
    // Hash used until the ALGORITHMS negotiation selects the concrete
    // BaseHashAlgo; the transcript engine switches to the selected one.
    HashAlgo defaultHashAlgo = HashAlgo::Sha256;

    // Optional injected incremental hash API; nullptr uses the built-in
    // FIPS 180-4 SHA-256/SHA-384 implementation.
    const HashApi* hashApi = nullptr;

    // Versions the verification host is willing to negotiate (highest first
    // preference is resolved by intersection with the responder list).
    std::vector<uint8_t> localVersions = {SPDM_VER_1_2, SPDM_VER_1_1,
                                         SPDM_VER_1_0};

    AlgorithmOffer offer = defaultAlgorithmOffer();

    // Crypto callbacks (required when the corresponding proof is present).
    SignatureVerifier signatureVerifier;
    MacVerifier macVerifier;

    // Enforce the DSP0274 capability dependency matrix on CAPABILITIES.
    bool enforceCapabilityMatrix = true;

    // When non-zero, override the signature domain length derived from the
    // selected BaseAsym bit (useful for synthetic test signatures).
    size_t signatureSizeOverride = 0;
};

// High-level SPDM v1.2 verification host: builds the request bytes (which are
// recorded verbatim into the transcript), parses and validates every
// response, drives the phase machine, maintains VCA/M1/M2/L1/L2/TH1/TH2
// transcripts and invokes the injected proof verifiers.
class SpdmVerifier {
public:
    explicit SpdmVerifier(VerifierConfig config);

    Phase phase() const { return phase_; }
    const Status& lastStatus() const { return lastStatus_; }
    bool established() const { return phase_ == Phase::Established; }

    uint8_t negotiatedVersion() const { return negotiatedVersion_; }
    HashAlgo activeHashAlgo() const { return transcript_.algo(); }
    uint32_t selectedBaseAsym() const { return algorithms_.baseAsymAlgo; }
    uint32_t selectedBaseHash() const { return algorithms_.baseHashAlgo; }
    uint32_t selectedDhe() const { return algorithms_.dheMask; }
    uint32_t selectedAead() const { return algorithms_.aeadMask; }

    const CapabilitiesResponse& capabilities() const { return capabilities_; }
    const AlgorithmsMessage& algorithms() const { return algorithms_; }
    const MeasurementsResponse& measurements() const { return measurements_; }
    const KeyExchangeRsp& keyExchangeRsp() const { return keyExchangeRsp_; }
    const FinishRsp& finishRsp() const { return finishRsp_; }
    const Transcript& transcript() const { return transcript_; }
    Transcript& transcript() { return transcript_; }

    size_t hashSize() const;
    size_t signatureSize() const;
    size_t dheKeySize() const;

    // Computed transcript digests (recomputed through the injected hash API).
    Bytes vcaHash() const;
    Bytes l1Hash() const;
    Bytes l2Hash() const;
    Status th1Hash(Bytes& out) const;
    Status th2Hash(Bytes& out) const;

    // ---- Request construction (records exact bytes into the transcript) ----
    Status buildGetVersion(Bytes& out);
    Status buildGetCapabilities(Bytes& out);
    Status buildNegotiateAlgorithms(Bytes& out);
    Status buildGetMeasurements(uint8_t attributes, uint8_t measurementIndex,
                                const uint8_t nonce[NONCE_SIZE], Bytes& out);
    Status buildKeyExchange(const uint8_t requesterNonce[NONCE_SIZE],
                            const uint8_t dheShare[], size_t dheShareSize,
                            Bytes& out);
    Status buildFinish(const Bytes& requesterSignature, Bytes& out);

    // ---- Response ingestion (dispatch + strict phase/replay enforcement) ----
    Status handleResponse(const Bytes& raw);
    Status handleVersion(const Bytes& raw);
    Status handleCapabilities(const Bytes& raw);
    Status handleAlgorithms(const Bytes& raw);
    Status handleMeasurements(const Bytes& raw);
    Status handleKeyExchangeRsp(const Bytes& raw);
    Status handleFinishRsp(const Bytes& raw);

    bool responseCodeSeen(uint8_t code) const;

private:
    Status setFailure(Error code, std::string message);
    Status expectResponse(uint8_t code, Phase requiredPhase);
    void markResponseSeen(uint8_t code);
    // A VCA message is the common prefix of VCA itself and the L1/TH
    // transcripts, so every VCA chunk is recorded into all of them in order.
    void recordVcaChunk(const Bytes& raw);
    HashAlgo hashAlgoFromSelection(uint32_t hashBit) const;

    VerifierConfig config_;
    const HashApi* hashApi_;
    Transcript transcript_;

    Phase phase_ = Phase::Idle;
    Status lastStatus_;

    uint8_t negotiatedVersion_ = 0;
    VersionResponse versionResponse_;
    CapabilitiesResponse capabilities_;
    AlgorithmsMessage algorithms_;
    MeasurementsResponse measurements_;
    KeyExchangeRsp keyExchangeRsp_;
    FinishRsp finishRsp_;

    Bytes l2Digest_;
    Bytes th1Digest_;
    Bytes th2Digest_;

    std::vector<uint8_t> seenResponseCodes_;
};

}  // namespace spdmv
