#pragma once

#include <cstring>
#include <cstdint>
#include <vector>

#include "spdmv/spdmv.hpp"

namespace spdmv_test {

using namespace spdmv;

struct Suite {
    HashAlgo hash = HashAlgo::Sha256;
    uint32_t hashBit = HASH_SHA256;
    uint32_t asymBit = ASYM_ECDSA_P256;
    uint32_t dheBit = DHE_SECP256R1;
    uint32_t aeadBit = AEAD_AES_128_GCM;
    size_t hashSize = 32;
    size_t asymSigSize = 64;
    size_t dheSize = 65;
};

inline Suite sha256Suite() {
    Suite s;
    s.hash = HashAlgo::Sha256;
    s.hashBit = HASH_SHA256;
    s.asymBit = ASYM_ECDSA_P256;
    s.dheBit = DHE_SECP256R1;
    s.aeadBit = AEAD_AES_128_GCM;
    s.hashSize = 32;
    s.asymSigSize = 64;
    s.dheSize = 65;
    return s;
}

inline Suite sha384Suite() {
    Suite s;
    s.hash = HashAlgo::Sha384;
    s.hashBit = HASH_SHA384;
    s.asymBit = ASYM_ECDSA_P384;
    s.dheBit = DHE_SECP384R1;
    s.aeadBit = AEAD_AES_256_GCM;
    s.hashSize = 48;
    s.asymSigSize = 96;
    s.dheSize = 97;
    return s;
}

inline Bytes fixedNonce(uint8_t seed) {
    Bytes nonce(NONCE_SIZE);
    for (size_t i = 0; i < NONCE_SIZE; ++i)
        nonce[i] = static_cast<uint8_t>(seed + static_cast<unsigned>(i) * 13u);
    return nonce;
}

// Deterministic test signature that expands an HMAC of the digest to the
// negotiated signature length.  It stands in for a real BaseAsym signature;
// the library under test only ever sees the transcript digest and the
// signature bytes and delegates verification to the injected callback.
inline Bytes expandTestSignature(HashAlgo algo, const Bytes& secret,
                                 const Bytes& digest, size_t sigSize) {
    Bytes out;
    uint32_t counter = 0;
    while (out.size() < sigSize) {
        Bytes message = digest;
        appendLe32(message, counter);
        Bytes block = hmacSha2(builtinHashApi(), algo, secret, message);
        appendBytes(out, block);
        ++counter;
    }
    out.resize(sigSize);
    return out;
}

inline bool verifyTestSignature(HashAlgo algo, const Bytes& secret,
                                 const Bytes& digest, const Bytes& signature) {
    Bytes expected = expandTestSignature(algo, secret, digest, signature.size());
    return signature.size() == expected.size() &&
           constantTimeEqual(signature.data(), expected.data(), signature.size());
}

// Scripted SPDM responder that mirrors the verifier's transcript assembly using
// the same library code, producing valid signatures / MACs for a legal flow.
class MockResponder {
public:
    explicit MockResponder(Suite suite)
        : suite_(suite),
          transcript_(builtinHashApi(), suite.hash),
          deviceSecret_(ascii("test-device-signing-secret")),
          sessionKey_(ascii("test-session-finish-key")) {}

    static Bytes ascii(const char* s) { return Bytes(s, s + std::strlen(s)); }

    Transcript& transcript() { return transcript_; }
    const Bytes& deviceSecret() const { return deviceSecret_; }
    const Bytes& sessionKey() const { return sessionKey_; }
    const Bytes& l2Digest() const { return l2_; }
    const Suite& suite() const { return suite_; }

    // Mirror the verifier's VCA prefix fan-out into L1/TH streams.
    void recordVcaChunk(const Bytes& message) {
        transcript_.append(TranscriptStream::Vca, message);
        transcript_.append(TranscriptStream::L1, message);
        transcript_.append(TranscriptStream::Th1, message);
        transcript_.append(TranscriptStream::Th2, message);
    }

    SignatureVerifier signatureVerifier() const {
        Suite s = suite_;
        Bytes secret = deviceSecret_;
        return [s, secret](const std::string&, const Bytes& digest,
                            const Bytes& signature) {
            return verifyTestSignature(s.hash, secret, digest, signature);
        };
    }

    MacVerifier macVerifier() const {
        Suite s = suite_;
        Bytes key = sessionKey_;
        return [s, key](const Bytes& th2Digest, const Bytes& verifyData) {
            Bytes expected =
                hmacSha2(builtinHashApi(), s.hash, key, th2Digest);
            return verifyData.size() == expected.size() &&
                   constantTimeEqual(verifyData.data(), expected.data(),
                                     verifyData.size());
        };
    }

    Bytes versionResponse(const Bytes& request) {
        Bytes response = buildVersionResponse(
            SPDM_HEADER_VERSION_NEGOTIATION,
            {SPDM_VER_1_0, SPDM_VER_1_1, SPDM_VER_1_2});
        recordVcaChunk(request);
        recordVcaChunk(response);
        return response;
    }

    Bytes capabilitiesResponse(const Bytes& request) {
        uint32_t flags = CAP_CERT | CAP_CHAL | CAP_MEAS | CAP_ENCRYPT |
                         CAP_MAC | CAP_KEY_EX;
        Bytes response =
            buildCapabilitiesResponse(SPDM_VER_1_2, 20, flags, 4096, 8192);
        recordVcaChunk(request);
        recordVcaChunk(response);
        return response;
    }

    Bytes algorithmsResponse(const Bytes& request) {
        Bytes response = buildAlgorithmsResponse(
            SPDM_VER_1_2, suite_.asymBit, suite_.hashBit, suite_.dheBit,
            suite_.aeadBit, KEY_SCHEDULE_HMAC_HASH);
        recordVcaChunk(request);
        recordVcaChunk(response);
        return response;
    }

    Bytes measurementsResponse(const Bytes& request) {
        Bytes record;
        Bytes value0 = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08};
        Bytes value1(48, 0x5A);
        appendBytes(record, buildMeasurementBlock(DMTF_MEASUREMENT_SPECIFICATION,
                                                  0, value0.data(),
                                                  value0.size()));
        appendBytes(record, buildMeasurementBlock(DMTF_MEASUREMENT_SPECIFICATION,
                                                  1, value1.data(),
                                                  value1.size()));

        Bytes body = buildMeasurementsResponse(SPDM_VER_1_2, 2, record, {});
        transcript_.append(TranscriptStream::L1, request);
        transcript_.append(TranscriptStream::Th1, request);
        transcript_.append(TranscriptStream::Th2, request);
        transcript_.append(TranscriptStream::L1, body);
        transcript_.append(TranscriptStream::Th1, body);
        transcript_.append(TranscriptStream::Th2, body);
        transcript_.append(TranscriptStream::L2, record);

        Bytes l1 = transcript_.digest(TranscriptStream::L1);
        Bytes signature = expandTestSignature(suite_.hash, deviceSecret_, l1,
                                              suite_.asymSigSize);
        l2_ = transcript_.digest(TranscriptStream::L2);
        return concatBytes(body, signature);
    }

    Bytes keyExchangeResponse(const Bytes& request) {
        Bytes responderNonce = fixedNonce(0x40);
        Bytes dheShare(suite_.dheSize, 0x33);
        Bytes body = buildKeyExchangeRsp(
            SPDM_VER_1_2, responderNonce.data(), l2_.data(), l2_.size(),
            dheShare.data(), dheShare.size(), {});
        transcript_.append(TranscriptStream::Th1, request);
        transcript_.append(TranscriptStream::Th2, request);
        transcript_.append(TranscriptStream::Th1, body);
        transcript_.append(TranscriptStream::Th2, body);

        Bytes th1;
        Status st = transcript_.thDigest(SPDM_VER_1_2, TH_STAGE_1, th1);
        if (!st.ok()) return {};
        Bytes signature = expandTestSignature(suite_.hash, deviceSecret_, th1,
                                               suite_.asymSigSize);
        return concatBytes(body, signature);
    }

    Bytes finishResponse(const Bytes& request) {
        Bytes headerOnly = buildFinishRsp(SPDM_VER_1_2, {});
        transcript_.append(TranscriptStream::Th2, request);
        transcript_.append(TranscriptStream::Th2, headerOnly);
        Bytes th2;
        Status st = transcript_.thDigest(SPDM_VER_1_2, TH_STAGE_2, th2);
        if (!st.ok()) return {};
        Bytes mac = hmacSha2(builtinHashApi(), suite_.hash, sessionKey_, th2);
        return concatBytes(headerOnly, mac);
    }

private:
    Suite suite_;
    Transcript transcript_;
    Bytes deviceSecret_;
    Bytes sessionKey_;
    Bytes l2_;
};

// End-to-end driver: builds host requests through SpdmVerifier and feeds the
// scripted MockResponder responses, exposing every step for negative tests.
struct HandshakeFlow {
    explicit HandshakeFlow(Suite suite, bool withProofs = true,
                           const HashApi* customHashApi = nullptr)
        : suite_(suite),
          mock_(suite),
          config_(makeFlowConfig(mock_, suite.hash, withProofs, customHashApi)),
          verifier_(config_) {}

    static VerifierConfig makeFlowConfig(const MockResponder& mock,
                                         HashAlgo algo, bool withProofs,
                                         const HashApi* customHashApi) {
        VerifierConfig config;
        config.defaultHashAlgo = algo;
        config.hashApi = customHashApi;  // nullptr -> built-in SHA-2
        config.offer = defaultAlgorithmOffer();
        if (withProofs) {
            config.signatureVerifier = mock.signatureVerifier();
            config.macVerifier = mock.macVerifier();
        }
        return config;
    }

    Status stepVca() {
        Status st = verifier_.buildGetVersion(request_);
        if (!st.ok()) return st;
        Bytes response = mock_.versionResponse(request_);
        st = verifier_.handleVersion(response);
        if (!st.ok()) return st;

        st = verifier_.buildGetCapabilities(request_);
        if (!st.ok()) return st;
        response = mock_.capabilitiesResponse(request_);
        st = verifier_.handleCapabilities(response);
        if (!st.ok()) return st;

        st = verifier_.buildNegotiateAlgorithms(request_);
        if (!st.ok()) return st;
        response = mock_.algorithmsResponse(request_);
        return verifier_.handleAlgorithms(response);
    }

    Status stepMeasurements(Bytes* responseOut = nullptr) {
        Bytes nonce = fixedNonce(0x01);
        Status st = verifier_.buildGetMeasurements(
            MEAS_ATTR_SIGNATURE_REQUESTED, MEASUREMENT_INDEX_ALL, nonce.data(),
            request_);
        if (!st.ok()) return st;
        Bytes response = mock_.measurementsResponse(request_);
        if (responseOut != nullptr) *responseOut = response;
        return verifier_.handleMeasurements(response);
    }

    Status buildKeyExchangeRequest() {
        Bytes nonce = fixedNonce(0x20);
        dheShare_.assign(suite_.dheSize, 0x44);
        return verifier_.buildKeyExchange(nonce.data(), dheShare_.data(),
                                          dheShare_.size(), request_);
    }

    Status stepKeyExchange(Bytes* responseOut = nullptr) {
        Status st = buildKeyExchangeRequest();
        if (!st.ok()) return st;
        Bytes response = mock_.keyExchangeResponse(request_);
        if (responseOut != nullptr) *responseOut = response;
        return verifier_.handleKeyExchangeRsp(response);
    }

    Status buildFinishRequest() {
        requesterSignature_.assign(suite_.asymSigSize, 0xAB);
        return verifier_.buildFinish(requesterSignature_, request_);
    }

    Status stepFinish(Bytes* responseOut = nullptr) {
        Status st = buildFinishRequest();
        if (!st.ok()) return st;
        Bytes response = mock_.finishResponse(request_);
        if (responseOut != nullptr) *responseOut = response;
        return verifier_.handleFinishRsp(response);
    }

    Suite suite_;
    MockResponder mock_;
    VerifierConfig config_;
    SpdmVerifier verifier_;
    Bytes request_;
    Bytes dheShare_;
    Bytes requesterSignature_;
};

}  // namespace spdmv_test
