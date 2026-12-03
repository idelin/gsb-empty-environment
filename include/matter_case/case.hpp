#pragma once

#include "matter_case/cert.hpp"
#include "matter_case/crypto.hpp"
#include "matter_case/tlv.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace matter_case::case_proto {

constexpr std::string_view kSigma2NonceLabel = "NCASE_Sigma2N";
constexpr std::string_view kSigma3NonceLabel = "NCASE_Sigma3N";
constexpr std::string_view kSigma2KeyInfo = "NCASE_Sigma2K";
constexpr std::string_view kSigma3KeyInfo = "NCASE_Sigma3K";
constexpr std::string_view kSessionKeyInfo = "NCASE_SessionKeys";

constexpr uint8_t kSigma1TagRandom = 1;
constexpr uint8_t kSigma1TagSessionId = 2;
constexpr uint8_t kSigma1TagEphemeralKey = 3;
constexpr uint8_t kSigma1TagDestinationId = 4;

constexpr uint8_t kSigma2TagRandom = 1;
constexpr uint8_t kSigma2TagSessionId = 2;
constexpr uint8_t kSigma2TagEphemeralKey = 3;
constexpr uint8_t kSigma2TagEncrypted = 4;

constexpr uint8_t kSigma3TagEncrypted = 1;

constexpr uint8_t kProtectedTagNoc = 1;
constexpr uint8_t kProtectedTagIcac = 2;
constexpr uint8_t kProtectedTagSignature = 3;

constexpr uint8_t kTbsTagInitiatorRandom = 1;
constexpr uint8_t kTbsTagInitiatorSessionId = 2;
constexpr uint8_t kTbsTagInitiatorEphemeralKey = 3;
constexpr uint8_t kTbsTagDestinationId = 4;
constexpr uint8_t kTbsTagResponderRandom = 5;
constexpr uint8_t kTbsTagResponderSessionId = 6;
constexpr uint8_t kTbsTagResponderEphemeralKey = 7;
constexpr uint8_t kTbsTagPeerNoc = 8;
constexpr uint8_t kTbsTagPeerIcac = 9;

struct Sigma1Message {
    Bytes raw;
    Bytes initiator_random;
    uint16_t initiator_session_id = 0;
    Bytes initiator_ephemeral_public_key;
    Bytes destination_id;
};

struct Sigma2Message {
    Bytes raw;
    Bytes responder_random;
    uint16_t responder_session_id = 0;
    Bytes responder_ephemeral_public_key;
    Bytes encrypted2;
};

struct Sigma3Message {
    Bytes raw;
    Bytes encrypted3;
};

struct ProtectedCertificatePayload {
    Bytes noc;
    Bytes icac;
    Bytes signature;
};

struct SessionKeys {
    std::array<uint8_t, kAes128KeyLength> initiator_to_responder{};
    std::array<uint8_t, kAes128KeyLength> responder_to_initiator{};
};

struct CompletedSession {
    SessionKeys keys;
    uint16_t initiator_session_id = 0;
    uint16_t responder_session_id = 0;
    cert::CertificateInfo peer_certificate;
};

struct LocalFabricIdentity {
    uint64_t fabric_id = 0;
    uint64_t node_id = 0;
    Bytes ipk;
    Bytes root_public_key;
    Bytes root_certificate;
    Bytes noc_certificate;
    Bytes icac_certificate;  // Empty when RCAC directly signs NOC.
    Bytes noc_private_key;
    cert::ValidationOptions peer_validation;
};

struct InitiatorConfig {
    LocalFabricIdentity local;
    uint64_t responder_node_id = 0;
    uint16_t initiator_session_id = 0;  // Zero asks the crypto random callback.
};

struct ResponderConfig {
    std::vector<LocalFabricIdentity> fabrics;
};

Result<Sigma1Message> parseSigma1(ByteView message);
Result<Sigma2Message> parseSigma2(ByteView message);
Result<Sigma3Message> parseSigma3(ByteView message);
Result<ProtectedCertificatePayload> parseProtectedPayload(ByteView plaintext);

Bytes encodeSigma1(const Sigma1Message& message);
Bytes encodeSigma2(const Sigma2Message& message);
Bytes encodeSigma3(const Sigma3Message& message);
Bytes encodeProtectedPayload(const ProtectedCertificatePayload& payload);

Result<Bytes> computeDestinationId(const CryptoCallbacks& crypto, ByteView ipk,
                                   ByteView initiator_random, ByteView root_public_key,
                                   uint64_t fabric_id, uint64_t destination_node_id);

Result<Bytes> deriveSigmaKey(const CryptoCallbacks& crypto, ByteView ecdh_secret,
                             ByteView ipk, ByteView transcript_hash,
                             std::string_view info_label);

Result<Bytes> buildSignatureTbs(const Sigma1Message& sigma1, const Sigma2Message& sigma2,
                               const ProtectedCertificatePayload& peer_payload);

struct InitiatorCompletion {
    Bytes sigma3;
    SessionKeys session_keys;
    cert::CertificateInfo responder_certificate;
};

class CaseInitiator {
public:
    CaseInitiator(CryptoCallbacks& crypto, InitiatorConfig config);

    Result<Bytes> startSigma1();
    Result<InitiatorCompletion> handleSigma2(ByteView sigma2_message);

    const Sigma1Message& sigma1() const { return sigma1_; }
    bool completed() const { return completed_; }

private:
    CryptoCallbacks& crypto_;
    InitiatorConfig config_;
    Sigma1Message sigma1_;
    EcdhKeyPair ephemeral_;
    Bytes shared_secret_;
    bool started_ = false;
    bool completed_ = false;
};

struct ResponderCompletion {
    SessionKeys session_keys;
    cert::CertificateInfo initiator_certificate;
};

class CaseResponder {
public:
    CaseResponder(CryptoCallbacks& crypto, ResponderConfig config);

    Result<Bytes> handleSigma1(ByteView sigma1_message);
    Result<ResponderCompletion> handleSigma3(ByteView sigma3_message);

    bool completed() const { return completed_; }

private:
    struct PendingSession {
        Sigma1Message sigma1;
        Sigma2Message sigma2;
        size_t fabric_index = 0;
        EcdhKeyPair ephemeral;
        Bytes shared_secret;
        Bytes s3_key;
    };

    CryptoCallbacks& crypto_;
    ResponderConfig config_;
    std::optional<PendingSession> pending_;
    bool completed_ = false;
};

}  // namespace matter_case::case_proto
