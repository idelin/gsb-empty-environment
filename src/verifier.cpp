#include "spdmv/verifier.hpp"

#include <algorithm>
#include <cstdio>

#include "spdmv/constants.hpp"
#include "spdmv/sha2.hpp"

namespace spdmv {

const char* phaseName(Phase phase) {
    switch (phase) {
        case Phase::Idle: return "Idle";
        case Phase::AwaitingVersion: return "AwaitingVersion";
        case Phase::VersionReceived: return "VersionReceived";
        case Phase::AwaitingCapabilities: return "AwaitingCapabilities";
        case Phase::CapabilitiesReceived: return "CapabilitiesReceived";
        case Phase::AwaitingAlgorithms: return "AwaitingAlgorithms";
        case Phase::AlgorithmsReceived: return "AlgorithmsReceived";
        case Phase::AwaitingMeasurements: return "AwaitingMeasurements";
        case Phase::MeasurementsReceived: return "MeasurementsReceived";
        case Phase::AwaitingKeyExchange: return "AwaitingKeyExchange";
        case Phase::KeyExchangeRspReceived: return "KeyExchangeRspReceived";
        case Phase::AwaitingFinish: return "AwaitingFinish";
        case Phase::Established: return "Established";
        case Phase::Failed: return "Failed";
    }
    return "Unknown";
}

SpdmVerifier::SpdmVerifier(VerifierConfig config)
    : config_(std::move(config)),
      hashApi_(config_.hashApi != nullptr ? config_.hashApi : &builtinHashApi()),
      transcript_(*hashApi_, config_.defaultHashAlgo) {}

Status SpdmVerifier::setFailure(Error code, std::string message) {
    lastStatus_ = Status::failure(code, std::move(message));
    return lastStatus_;
}

bool SpdmVerifier::responseCodeSeen(uint8_t code) const {
    return std::find(seenResponseCodes_.begin(), seenResponseCodes_.end(), code) !=
           seenResponseCodes_.end();
}

void SpdmVerifier::markResponseSeen(uint8_t code) {
    seenResponseCodes_.push_back(code);
}

void SpdmVerifier::recordVcaChunk(const Bytes& raw) {
    transcript_.append(TranscriptStream::Vca, raw);
    transcript_.append(TranscriptStream::L1, raw);
    transcript_.append(TranscriptStream::Th1, raw);
    transcript_.append(TranscriptStream::Th2, raw);
}

Status SpdmVerifier::expectResponse(uint8_t code, Phase requiredPhase) {
    if (responseCodeSeen(code)) {
        return setFailure(Error::ReplayDetected,
                          "response code 0x" +
                              [](uint8_t v) {
                                  char buf[4];
                                  std::snprintf(buf, sizeof(buf), "%02X", v);
                                  return std::string(buf);
                              }(code) +
                              " was already accepted; replaying an old phase response is rejected");
    }
    if (phase_ != requiredPhase) {
        return setFailure(
            Error::PhaseSkip,
            std::string("response code 0x") +
                [](uint8_t v) {
                    char buf[4];
                    std::snprintf(buf, sizeof(buf), "%02X", v);
                    return std::string(buf);
                }(code) +
                " arrived in phase " + phaseName(phase_) +
                " but phase " + phaseName(requiredPhase) + " is required (phase skip)");
    }
    return Status::success();
}

HashAlgo SpdmVerifier::hashAlgoFromSelection(uint32_t hashBit) const {
    if (hashBit == HASH_SHA384) return HashAlgo::Sha384;
    if (hashBit == HASH_SHA256) return HashAlgo::Sha256;
    return config_.defaultHashAlgo;
}

size_t SpdmVerifier::hashSize() const {
    size_t fromSelection = baseHashDigestSize(algorithms_.baseHashAlgo);
    return fromSelection != 0 ? fromSelection : transcript_.digestSize();
}

size_t SpdmVerifier::signatureSize() const {
    if (config_.signatureSizeOverride != 0) {
        return config_.signatureSizeOverride;
    }
    return asymRawSignatureSize(algorithms_.baseAsymAlgo);
}

size_t SpdmVerifier::dheKeySize() const {
    return dhePublicKeySize(algorithms_.dheMask);
}

Bytes SpdmVerifier::vcaHash() const {
    return transcript_.digest(TranscriptStream::Vca);
}

Bytes SpdmVerifier::l1Hash() const {
    return transcript_.digest(TranscriptStream::L1);
}

Bytes SpdmVerifier::l2Hash() const {
    return transcript_.digest(TranscriptStream::L2);
}

Status SpdmVerifier::th1Hash(Bytes& out) const {
    uint8_t version = negotiatedVersion_ != 0 ? negotiatedVersion_ : SPDM_VER_1_2;
    return transcript_.thDigest(version, TH_STAGE_1, out);
}

Status SpdmVerifier::th2Hash(Bytes& out) const {
    uint8_t version = negotiatedVersion_ != 0 ? negotiatedVersion_ : SPDM_VER_1_2;
    return transcript_.thDigest(version, TH_STAGE_2, out);
}

// ---------------------------------------------------------------------------
// Request construction
// ---------------------------------------------------------------------------
Status SpdmVerifier::buildGetVersion(Bytes& out) {
    if (phase_ != Phase::Idle) {
        return setFailure(Error::NotAllowedInPhase,
                          "GET_VERSION can only be built from Idle");
    }
    out = buildGetVersionRequest(SPDM_HEADER_VERSION_NEGOTIATION);
    recordVcaChunk(out);
    phase_ = Phase::AwaitingVersion;
    lastStatus_ = Status::success();
    return lastStatus_;
}

Status SpdmVerifier::buildGetCapabilities(Bytes& out) {
    if (phase_ != Phase::VersionReceived) {
        return setFailure(Error::NotAllowedInPhase,
                          "GET_CAPABILITIES requires a completed VERSION exchange");
    }
    out = buildGetCapabilitiesRequest(negotiatedVersion_);
    recordVcaChunk(out);
    phase_ = Phase::AwaitingCapabilities;
    lastStatus_ = Status::success();
    return lastStatus_;
}

Status SpdmVerifier::buildNegotiateAlgorithms(Bytes& out) {
    if (phase_ != Phase::CapabilitiesReceived) {
        return setFailure(Error::NotAllowedInPhase,
                          "NEGOTIATE_ALGORITHMS requires a completed CAPABILITIES exchange");
    }
    out = buildNegotiateAlgorithmsRequest(negotiatedVersion_, config_.offer);
    recordVcaChunk(out);
    phase_ = Phase::AwaitingAlgorithms;
    lastStatus_ = Status::success();
    return lastStatus_;
}

Status SpdmVerifier::buildGetMeasurements(uint8_t attributes,
                                          uint8_t measurementIndex,
                                          const uint8_t nonce[NONCE_SIZE],
                                          Bytes& out) {
    if (phase_ != Phase::AlgorithmsReceived) {
        return setFailure(Error::NotAllowedInPhase,
                          "GET_MEASUREMENTS requires a completed ALGORITHMS exchange");
    }
    if (nonce == nullptr) {
        return setFailure(Error::CallbackMissing, "measurement nonce is null");
    }
    out = buildGetMeasurementsRequest(negotiatedVersion_, attributes,
                                     measurementIndex, nonce);
    // The measurement request belongs to L1 and to both TH streams.
    transcript_.append(TranscriptStream::L1, out);
    transcript_.append(TranscriptStream::Th1, out);
    transcript_.append(TranscriptStream::Th2, out);
    phase_ = Phase::AwaitingMeasurements;
    lastStatus_ = Status::success();
    return lastStatus_;
}

Status SpdmVerifier::buildKeyExchange(const uint8_t requesterNonce[NONCE_SIZE],
                                      const uint8_t dheShare[],
                                      size_t dheShareSize, Bytes& out) {
    if (phase_ != Phase::MeasurementsReceived) {
        return setFailure(Error::NotAllowedInPhase,
                          "KEY_EXCHANGE requires completed MEASUREMENTS verification");
    }
    if (requesterNonce == nullptr || dheShare == nullptr || dheShareSize == 0) {
        return setFailure(Error::Truncated, "KEY_EXCHANGE nonce/DHE share missing");
    }
    out = buildKeyExchangeRequest(negotiatedVersion_, requesterNonce,
                                  l2Digest_.data(), l2Digest_.size(),
                                  dheShare, dheShareSize);
    transcript_.append(TranscriptStream::Th1, out);
    transcript_.append(TranscriptStream::Th2, out);
    phase_ = Phase::AwaitingKeyExchange;
    lastStatus_ = Status::success();
    return lastStatus_;
}

Status SpdmVerifier::buildFinish(const Bytes& requesterSignature, Bytes& out) {
    if (phase_ != Phase::KeyExchangeRspReceived) {
        return setFailure(Error::NotAllowedInPhase,
                          "FINISH requires a verified KEY_EXCHANGE_RSP");
    }
    out = buildFinishRequest(negotiatedVersion_, requesterSignature);
    // FINISH extends TH2 only (TH1 was sealed at KEY_EXCHANGE_RSP).
    transcript_.append(TranscriptStream::Th2, out);
    phase_ = Phase::AwaitingFinish;
    lastStatus_ = Status::success();
    return lastStatus_;
}

// ---------------------------------------------------------------------------
// Response handling
// ---------------------------------------------------------------------------
Status SpdmVerifier::handleResponse(const Bytes& raw) {
    MessageHeader header;
    Status st = readHeader(raw, header);
    if (!st.ok()) {
        return setFailure(st.code, st.message);
    }
    switch (header.requestResponseCode) {
        case CODE_VERSION:
            return handleVersion(raw);
        case CODE_CAPABILITIES:
            return handleCapabilities(raw);
        case CODE_ALGORITHMS:
            return handleAlgorithms(raw);
        case CODE_MEASUREMENTS:
            return handleMeasurements(raw);
        case CODE_KEY_EXCHANGE_RSP:
            return handleKeyExchangeRsp(raw);
        case CODE_FINISH_RSP:
            return handleFinishRsp(raw);
        default:
            return setFailure(Error::UnknownCode,
                              "no handler for SPDM response code 0x" +
                                  [](uint8_t v) {
                                      char buf[4];
                                      std::snprintf(buf, sizeof(buf), "%02X", v);
                                      return std::string(buf);
                                  }(header.requestResponseCode));
    }
}

Status SpdmVerifier::handleVersion(const Bytes& raw) {
    VersionResponse parsed;
    Status st = parseVersionResponse(raw, parsed);
    if (!st.ok()) return setFailure(st.code, st.message);
    st = expectResponse(CODE_VERSION, Phase::AwaitingVersion);
    if (!st.ok()) return st;

    uint8_t selected = 0;
    st = selectCommonVersion(config_.localVersions, parsed.versions, selected);
    if (!st.ok()) return setFailure(st.code, st.message);
    negotiatedVersion_ = selected;
    versionResponse_ = std::move(parsed);

    recordVcaChunk(raw);
    markResponseSeen(CODE_VERSION);
    phase_ = Phase::VersionReceived;
    lastStatus_ = Status::success();
    return lastStatus_;
}

Status SpdmVerifier::handleCapabilities(const Bytes& raw) {
    CapabilitiesResponse parsed;
    Status st = parseCapabilitiesResponse(raw, parsed);
    if (!st.ok()) return setFailure(st.code, st.message);
    st = expectResponse(CODE_CAPABILITIES, Phase::AwaitingCapabilities);
    if (!st.ok()) return st;

    capabilities_ = parsed;
    if (config_.enforceCapabilityMatrix) {
        CapabilityReport report;
        st = validateCapabilityMatrix(capabilities_, &report);
        if (!st.ok()) return setFailure(st.code, st.message);
    }

    recordVcaChunk(raw);
    markResponseSeen(CODE_CAPABILITIES);
    phase_ = Phase::CapabilitiesReceived;
    lastStatus_ = Status::success();
    return lastStatus_;
}

Status SpdmVerifier::handleAlgorithms(const Bytes& raw) {
    AlgorithmsMessage parsed;
    Status st = parseAlgorithmsMessage(raw, parsed);
    if (!st.ok()) return setFailure(st.code, st.message);
    st = expectResponse(CODE_ALGORITHMS, Phase::AwaitingAlgorithms);
    if (!st.ok()) return st;

    AlgorithmReport report;
    st = validateAlgorithmSelection(parsed, config_.offer, &report);
    if (!st.ok()) return setFailure(st.code, st.message);

    algorithms_ = std::move(parsed);
    transcript_.setHashApi(*hashApi_,
                           hashAlgoFromSelection(algorithms_.baseHashAlgo));

    recordVcaChunk(raw);
    markResponseSeen(CODE_ALGORITHMS);
    phase_ = Phase::AlgorithmsReceived;
    lastStatus_ = Status::success();
    return lastStatus_;
}

Status SpdmVerifier::handleMeasurements(const Bytes& raw) {
    size_t sigSize = signatureSize();
    MeasurementsResponse parsed;
    Status st = parseMeasurementsResponse(raw, sigSize, parsed);
    if (!st.ok()) return setFailure(st.code, st.message);
    st = expectResponse(CODE_MEASUREMENTS, Phase::AwaitingMeasurements);
    if (!st.ok()) return st;

    // The signed transcript covers the response body without the trailing
    // signature domain.  Feed exactly those bytes to L1 and the TH streams.
    size_t signedBodyLength = raw.size() - parsed.signature.size();
    transcript_.append(TranscriptStream::L1, raw.data(), signedBodyLength);
    transcript_.append(TranscriptStream::Th1, raw.data(), signedBodyLength);
    transcript_.append(TranscriptStream::Th2, raw.data(), signedBodyLength);

    // L2 is the validated DMTF measurement-block record only.
    transcript_.append(TranscriptStream::L2, parsed.measurementRecord);

    Bytes l1 = transcript_.digest(TranscriptStream::L1);
    if (!parsed.signature.empty()) {
        if (!config_.signatureVerifier) {
            return setFailure(Error::CallbackMissing,
                              "measurement signature present but no SignatureVerifier injected");
        }
        std::string scheme = baseAsymName(algorithms_.baseAsymAlgo);
        if (!config_.signatureVerifier(scheme, l1, parsed.signature)) {
            return setFailure(Error::SignatureInvalid,
                              "MEASUREMENTS signature verification failed over L1 transcript");
        }
    }

    l2Digest_ = transcript_.digest(TranscriptStream::L2);
    measurements_ = std::move(parsed);
    markResponseSeen(CODE_MEASUREMENTS);
    phase_ = Phase::MeasurementsReceived;
    lastStatus_ = Status::success();
    return lastStatus_;
}

Status SpdmVerifier::handleKeyExchangeRsp(const Bytes& raw) {
    size_t hSize = hashSize();
    size_t dSize = dheKeySize();
    size_t sSize = signatureSize();
    KeyExchangeRsp parsed;
    Status st = parseKeyExchangeRsp(raw, hSize, dSize, sSize, parsed);
    if (!st.ok()) return setFailure(st.code, st.message);
    st = expectResponse(CODE_KEY_EXCHANGE_RSP, Phase::AwaitingKeyExchange);
    if (!st.ok()) return st;
    if (dSize == 0) {
        return setFailure(Error::AlgoUnsupported,
                          "negotiated DHE bit has no known public-key size");
    }

    size_t signedBodyLength = raw.size() - parsed.signature.size();
    transcript_.append(TranscriptStream::Th1, raw.data(), signedBodyLength);
    transcript_.append(TranscriptStream::Th2, raw.data(), signedBodyLength);

    // Transcript consistency: the responder's measurement summary must equal
    // the L2 block-record digest we computed from the validated blocks.
    if (parsed.measurementSummaryHash.size() != l2Digest_.size() ||
        !constantTimeEqual(parsed.measurementSummaryHash.data(),
                           l2Digest_.data(), l2Digest_.size())) {
        return setFailure(Error::TranscriptOrder,
                          "KEY_EXCHANGE_RSP MeasurementSummaryHash does not match L2");
    }

    Bytes th1;
    st = th1Hash(th1);
    if (!st.ok()) return setFailure(st.code, st.message);

    if (!parsed.signature.empty()) {
        if (!config_.signatureVerifier) {
            return setFailure(Error::CallbackMissing,
                              "KEY_EXCHANGE_RSP signature present but no SignatureVerifier injected");
        }
        std::string scheme = baseAsymName(algorithms_.baseAsymAlgo);
        if (!config_.signatureVerifier(scheme, th1, parsed.signature)) {
            return setFailure(Error::SignatureInvalid,
                              "KEY_EXCHANGE_RSP signature verification failed over TH1");
        }
    }

    keyExchangeRsp_ = std::move(parsed);
    markResponseSeen(CODE_KEY_EXCHANGE_RSP);
    phase_ = Phase::KeyExchangeRspReceived;
    lastStatus_ = Status::success();
    return lastStatus_;
}

Status SpdmVerifier::handleFinishRsp(const Bytes& raw) {
    size_t hSize = hashSize();
    FinishRsp parsed;
    Status st = parseFinishRsp(raw, hSize, parsed);
    if (!st.ok()) return setFailure(st.code, st.message);
    st = expectResponse(CODE_FINISH_RSP, Phase::AwaitingFinish);
    if (!st.ok()) return st;

    // Strip the trailing HMAC verification data from the TH2 transcript body.
    size_t bodyLength = raw.size() - parsed.verifyData.size();
    transcript_.append(TranscriptStream::Th2, raw.data(), bodyLength);

    Bytes th2;
    st = th2Hash(th2);
    if (!st.ok()) return setFailure(st.code, st.message);

    if (!parsed.verifyData.empty()) {
        if (!config_.macVerifier) {
            return setFailure(Error::CallbackMissing,
                              "FINISH_RSP verification data present but no MacVerifier injected");
        }
        if (!config_.macVerifier(th2, parsed.verifyData)) {
            return setFailure(Error::MacInvalid,
                              "FINISH_RSP HMAC verification failed over TH2");
        }
    }

    finishRsp_ = std::move(parsed);
    markResponseSeen(CODE_FINISH_RSP);
    phase_ = Phase::Established;
    lastStatus_ = Status::success();
    return lastStatus_;
}

}  // namespace spdmv
