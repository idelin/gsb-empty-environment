#include "matter_case/case.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <utility>

namespace matter_case::case_proto {

namespace {

ByteView labelView(std::string_view label) {
    return ByteView(label);
}

Result<Bytes> transcriptSha256(const CryptoCallbacks& crypto,
                               std::initializer_list<ByteView> parts) {
    Bytes transcript = concatBytes(parts);
    return cryptoSha256(crypto, ByteView(transcript));
}

Result<SessionKeys> deriveSessionKeys(const CryptoCallbacks& crypto, ByteView shared_secret,
                                     ByteView ipk, const Bytes& sigma1_raw,
                                     const Bytes& sigma2_raw, const Bytes& sigma3_raw) {
    Result<Bytes> transcript =
        transcriptSha256(crypto, {ByteView(sigma1_raw), ByteView(sigma2_raw), ByteView(sigma3_raw)});
    if (!transcript) return transcript.error();

    Bytes salt = concatBytes({ipk, ByteView(transcript.value())});
    Result<Bytes> material =
        cryptoHkdfSha256(crypto, shared_secret, ByteView(salt), labelView(kSessionKeyInfo),
                         sizeof(SessionKeys));
    if (!material) return material.error();

    SessionKeys keys;
    std::copy_n(material.value().begin(), kAes128KeyLength,
                keys.initiator_to_responder.begin());
    std::copy_n(material.value().begin() + kAes128KeyLength, kAes128KeyLength,
                keys.responder_to_initiator.begin());
    return keys;
}

Result<ProtectedCertificatePayload> openProtectedPayload(
    const CryptoCallbacks& crypto, ByteView key, std::string_view nonce_label,
    ByteView sealed) {
    Result<Bytes> plaintext =
        cryptoAesCcmOpen(crypto, key, labelView(nonce_label), ByteView{}, sealed);
    if (!plaintext) return plaintext.error();
    return parseProtectedPayload(plaintext.value());
}

Status validateLocalIdentity(const LocalFabricIdentity& identity) {
    if (identity.fabric_id == 0 || identity.ipk.size() != kIpKLength ||
        !isUncompressedP256PublicKey(identity.root_public_key) ||
        identity.root_certificate.empty() || identity.noc_certificate.empty() ||
        identity.noc_private_key.size() != kP256PrivateKeyLength ||
        !cert::isValidOperationalNodeId(identity.node_id))
        return Status::failure(ErrorCode::InvalidArgument,
                               "invalid local Fabric identity configuration");

    Result<cert::CertificateInfo> root = cert::parseCertificate(identity.root_certificate);
    if (!root) return Status{false, root.error()};
    if (root.value().fabric_id != identity.fabric_id ||
        root.value().public_key != identity.root_public_key)
        return Status::failure(ErrorCode::FabricMismatch,
                               "configured RCAC does not match Fabric ID or root public key");

    Result<cert::CertificateInfo> noc = cert::parseCertificate(identity.noc_certificate);
    if (!noc) return Status{false, noc.error()};
    if (noc.value().fabric_id != identity.fabric_id ||
        noc.value().node_id != identity.node_id)
        return Status::failure(ErrorCode::FabricMismatch,
                               "configured NOC does not match Fabric ID or Node ID");

    if (!identity.icac_certificate.empty()) {
        Result<cert::CertificateInfo> intermediate =
            cert::parseCertificate(identity.icac_certificate);
        if (!intermediate) return Status{false, intermediate.error()};
        if (intermediate.value().fabric_id != identity.fabric_id)
            return Status::failure(ErrorCode::FabricMismatch,
                                   "configured ICAC does not match Fabric ID");
    }
    return Status::success();
}

}  // namespace

Result<Sigma1Message> parseSigma1(ByteView message) {
    Bytes raw(message.data, message.data + message.size);
    Result<tlv::Element> root_result = tlv::decodeRoot(raw);
    if (!root_result) return root_result.error();
    tlv::Element root = std::move(root_result.value());
    if (root.type != tlv::ElementType::Structure)
        return Result<Sigma1Message>(ErrorCode::InvalidMessage, "Sigma1 must be a structure");

    Sigma1Message parsed;
    parsed.raw = std::move(raw);

    if (!root.getContextBytes(kSigma1TagRandom, parsed.initiator_random) ||
        parsed.initiator_random.size() != kCaseRandomLength)
        return Result<Sigma1Message>(ErrorCode::InvalidRandomLength,
                                     "Sigma1 initiatorRandom must be 32 bytes");

    uint64_t session_id = 0;
    if (!root.getContextUInt(kSigma1TagSessionId, session_id) || session_id == 0 ||
        session_id > UINT16_MAX)
        return Result<Sigma1Message>(ErrorCode::InvalidSessionId,
                                     "Sigma1 initiatorSessionId must be a nonzero uint16");
    parsed.initiator_session_id = static_cast<uint16_t>(session_id);

    if (!root.getContextBytes(kSigma1TagEphemeralKey, parsed.initiator_ephemeral_public_key) ||
        !isUncompressedP256PublicKey(parsed.initiator_ephemeral_public_key))
        return Result<Sigma1Message>(ErrorCode::InvalidEphemeralPublicKey,
                                     "Sigma1 ephemeral key must be a 65-byte P-256 point");

    if (!root.getContextBytes(kSigma1TagDestinationId, parsed.destination_id) ||
        parsed.destination_id.size() != kDestinationIdLength)
        return Result<Sigma1Message>(ErrorCode::InvalidDestinationId,
                                     "Sigma1 destinationId must be 32 bytes");

    return parsed;
}

Result<Sigma2Message> parseSigma2(ByteView message) {
    Bytes raw(message.data, message.data + message.size);
    Result<tlv::Element> root_result = tlv::decodeRoot(raw);
    if (!root_result) return root_result.error();
    tlv::Element root = std::move(root_result.value());
    if (root.type != tlv::ElementType::Structure)
        return Result<Sigma2Message>(ErrorCode::InvalidMessage, "Sigma2 must be a structure");

    Sigma2Message parsed;
    parsed.raw = std::move(raw);

    if (!root.getContextBytes(kSigma2TagRandom, parsed.responder_random) ||
        parsed.responder_random.size() != kCaseRandomLength)
        return Result<Sigma2Message>(ErrorCode::InvalidRandomLength,
                                     "Sigma2 responderRandom must be 32 bytes");

    uint64_t session_id = 0;
    if (!root.getContextUInt(kSigma2TagSessionId, session_id) || session_id == 0 ||
        session_id > UINT16_MAX)
        return Result<Sigma2Message>(ErrorCode::InvalidSessionId,
                                     "Sigma2 responderSessionId must be a nonzero uint16");
    parsed.responder_session_id = static_cast<uint16_t>(session_id);

    if (!root.getContextBytes(kSigma2TagEphemeralKey, parsed.responder_ephemeral_public_key) ||
        !isUncompressedP256PublicKey(parsed.responder_ephemeral_public_key))
        return Result<Sigma2Message>(ErrorCode::InvalidEphemeralPublicKey,
                                     "Sigma2 ephemeral key must be a 65-byte P-256 point");

    if (!root.getContextBytes(kSigma2TagEncrypted, parsed.encrypted2) ||
        parsed.encrypted2.size() < kAesCcmTagLength)
        return Result<Sigma2Message>(ErrorCode::InvalidMessage, "Sigma2 encrypted2 is too short");

    return parsed;
}

Result<Sigma3Message> parseSigma3(ByteView message) {
    Bytes raw(message.data, message.data + message.size);
    Result<tlv::Element> root_result = tlv::decodeRoot(raw);
    if (!root_result) return root_result.error();
    tlv::Element root = std::move(root_result.value());
    if (root.type != tlv::ElementType::Structure)
        return Result<Sigma3Message>(ErrorCode::InvalidMessage, "Sigma3 must be a structure");

    Sigma3Message parsed;
    parsed.raw = std::move(raw);
    if (!root.getContextBytes(kSigma3TagEncrypted, parsed.encrypted3) ||
        parsed.encrypted3.size() < kAesCcmTagLength)
        return Result<Sigma3Message>(ErrorCode::InvalidMessage, "Sigma3 encrypted3 is too short");
    return parsed;
}

Result<ProtectedCertificatePayload> parseProtectedPayload(ByteView plaintext) {
    Result<tlv::Element> root_result = tlv::decodeRoot(
        Bytes(plaintext.data, plaintext.data + plaintext.size));
    if (!root_result) return root_result.error();
    tlv::Element root = std::move(root_result.value());
    if (root.type != tlv::ElementType::Structure)
        return Result<ProtectedCertificatePayload>(ErrorCode::InvalidMessage,
                                                    "protected payload must be a structure");

    ProtectedCertificatePayload payload;
    if (!root.getContextBytes(kProtectedTagNoc, payload.noc) || payload.noc.empty())
        return Result<ProtectedCertificatePayload>(ErrorCode::CertificateParse,
                                                    "protected payload missing NOC");
    root.getContextBytes(kProtectedTagIcac, payload.icac);
    if (!root.getContextBytes(kProtectedTagSignature, payload.signature) ||
        payload.signature.empty())
        return Result<ProtectedCertificatePayload>(ErrorCode::SignatureInvalid,
                                                    "protected payload missing signature");
    return payload;
}

Bytes encodeSigma1(const Sigma1Message& message) {
    tlv::Writer writer;
    writer.startStructure();
    writer.writeBytes(tlv::Tag::context(kSigma1TagRandom), message.initiator_random);
    writer.writeUInt16(tlv::Tag::context(kSigma1TagSessionId), message.initiator_session_id);
    writer.writeBytes(tlv::Tag::context(kSigma1TagEphemeralKey),
                      message.initiator_ephemeral_public_key);
    writer.writeBytes(tlv::Tag::context(kSigma1TagDestinationId), message.destination_id);
    writer.endContainer();
    return writer.take();
}

Bytes encodeSigma2(const Sigma2Message& message) {
    tlv::Writer writer;
    writer.startStructure();
    writer.writeBytes(tlv::Tag::context(kSigma2TagRandom), message.responder_random);
    writer.writeUInt16(tlv::Tag::context(kSigma2TagSessionId), message.responder_session_id);
    writer.writeBytes(tlv::Tag::context(kSigma2TagEphemeralKey),
                      message.responder_ephemeral_public_key);
    writer.writeBytes(tlv::Tag::context(kSigma2TagEncrypted), message.encrypted2);
    writer.endContainer();
    return writer.take();
}

Bytes encodeSigma3(const Sigma3Message& message) {
    tlv::Writer writer;
    writer.startStructure();
    writer.writeBytes(tlv::Tag::context(kSigma3TagEncrypted), message.encrypted3);
    writer.endContainer();
    return writer.take();
}

Bytes encodeProtectedPayload(const ProtectedCertificatePayload& payload) {
    tlv::Writer writer;
    writer.startStructure();
    writer.writeBytes(tlv::Tag::context(kProtectedTagNoc), payload.noc);
    if (!payload.icac.empty())
        writer.writeBytes(tlv::Tag::context(kProtectedTagIcac), payload.icac);
    writer.writeBytes(tlv::Tag::context(kProtectedTagSignature), payload.signature);
    writer.endContainer();
    return writer.take();
}

Result<Bytes> computeDestinationId(const CryptoCallbacks& crypto, ByteView ipk,
                                 ByteView initiator_random, ByteView root_public_key,
                                 uint64_t fabric_id, uint64_t destination_node_id) {
    Bytes binding = concatBytes({initiator_random, root_public_key,
                                 ByteView(le64Bytes(fabric_id)),
                                 ByteView(le64Bytes(destination_node_id))});
    return cryptoHmacSha256(crypto, ipk, {ByteView(binding)});
}

Result<Bytes> deriveSigmaKey(const CryptoCallbacks& crypto, ByteView ecdh_secret,
                            ByteView ipk, ByteView transcript_hash,
                            std::string_view info_label) {
    Bytes salt = concatBytes({ipk, transcript_hash});
    return cryptoHkdfSha256(crypto, ecdh_secret, ByteView(salt), labelView(info_label),
                            kAes128KeyLength);
}

Result<Bytes> buildSignatureTbs(const Sigma1Message& sigma1, const Sigma2Message& sigma2,
                               const ProtectedCertificatePayload& peer_payload) {
    if (sigma1.initiator_random.size() != kCaseRandomLength ||
        sigma2.responder_random.size() != kCaseRandomLength ||
        sigma1.initiator_ephemeral_public_key.size() != kP256UncompressedPublicKeyLength ||
        sigma2.responder_ephemeral_public_key.size() != kP256UncompressedPublicKeyLength ||
        peer_payload.noc.empty())
        return Result<Bytes>(ErrorCode::InvalidArgument, "invalid CASE TBS inputs");

    tlv::Writer writer;
    writer.startStructure();
    writer.writeBytes(tlv::Tag::context(kTbsTagInitiatorRandom), sigma1.initiator_random);
    writer.writeUInt16(tlv::Tag::context(kTbsTagInitiatorSessionId),
                       sigma1.initiator_session_id);
    writer.writeBytes(tlv::Tag::context(kTbsTagInitiatorEphemeralKey),
                      sigma1.initiator_ephemeral_public_key);
    writer.writeBytes(tlv::Tag::context(kTbsTagDestinationId), sigma1.destination_id);
    writer.writeBytes(tlv::Tag::context(kTbsTagResponderRandom), sigma2.responder_random);
    writer.writeUInt16(tlv::Tag::context(kTbsTagResponderSessionId),
                       sigma2.responder_session_id);
    writer.writeBytes(tlv::Tag::context(kTbsTagResponderEphemeralKey),
                      sigma2.responder_ephemeral_public_key);
    writer.writeBytes(tlv::Tag::context(kTbsTagPeerNoc), peer_payload.noc);
    if (!peer_payload.icac.empty())
        writer.writeBytes(tlv::Tag::context(kTbsTagPeerIcac), peer_payload.icac);
    writer.endContainer();
    return writer.take();
}

CaseInitiator::CaseInitiator(CryptoCallbacks& crypto, InitiatorConfig config)
    : crypto_(crypto), config_(std::move(config)) {}

Result<Bytes> CaseInitiator::startSigma1() {
    Status crypto_status = validateCryptoCallbacks(crypto_);
    if (!crypto_status) return crypto_status.error;
    if (started_) return Result<Bytes>(ErrorCode::HandshakeState, "Sigma1 already started");

    const LocalFabricIdentity& local = config_.local;
    Status identity_status = validateLocalIdentity(local);
    if (!identity_status) return identity_status.error;
    if (!cert::isValidOperationalNodeId(config_.responder_node_id))
        return Result<Bytes>(ErrorCode::InvalidArgument, "invalid destination Node ID");

    Result<Bytes> random = cryptoRandom(crypto_, kCaseRandomLength);
    if (!random) return random.error();

    uint16_t session_id = config_.initiator_session_id;
    if (session_id == 0) {
        Result<Bytes> session_bytes = cryptoRandom(crypto_, 2);
        if (!session_bytes) return session_bytes.error();
        session_id = readLe16(session_bytes.value().data());
        if (session_id == 0) session_id = 1;
    }

    Result<EcdhKeyPair> ephemeral = cryptoGenerateP256KeyPair(crypto_);
    if (!ephemeral) return ephemeral.error();
    ephemeral_ = std::move(ephemeral.value());

    Result<Bytes> destination = computeDestinationId(
        crypto_, local.ipk, random.value(), local.root_public_key, local.fabric_id,
        config_.responder_node_id);
    if (!destination) return destination.error();

    sigma1_.initiator_random = std::move(random.value());
    sigma1_.initiator_session_id = session_id;
    sigma1_.initiator_ephemeral_public_key = ephemeral_.public_key;
    sigma1_.destination_id = std::move(destination.value());
    sigma1_.raw = encodeSigma1(sigma1_);
    started_ = true;
    return sigma1_.raw;
}

Result<InitiatorCompletion> CaseInitiator::handleSigma2(ByteView sigma2_message) {
    Status crypto_status = validateCryptoCallbacks(crypto_);
    if (!crypto_status) return crypto_status.error;
    if (!started_)
        return Result<InitiatorCompletion>(ErrorCode::HandshakeState, "Sigma1 was not started");
    if (completed_)
        return Result<InitiatorCompletion>(ErrorCode::HandshakeState, "handshake already completed");

    Result<Sigma2Message> sigma2_result = parseSigma2(sigma2_message);
    if (!sigma2_result) return sigma2_result.error();
    Sigma2Message sigma2 = std::move(sigma2_result.value());

    Result<Bytes> shared =
        cryptoEcdh(crypto_, ephemeral_.private_key, sigma2.responder_ephemeral_public_key);
    if (!shared) return shared.error();
    shared_secret_ = std::move(shared.value());

    Result<Bytes> sigma1_hash = cryptoSha256(crypto_, ByteView(sigma1_.raw));
    if (!sigma1_hash) return sigma1_hash.error();
    Result<Bytes> s2_key = deriveSigmaKey(crypto_, shared_secret_, config_.local.ipk,
                                         sigma1_hash.value(), kSigma2KeyInfo);
    if (!s2_key) return s2_key.error();

    Result<ProtectedCertificatePayload> responder_payload =
        openProtectedPayload(crypto_, s2_key.value(), kSigma2NonceLabel, sigma2.encrypted2);
    if (!responder_payload) return responder_payload.error();

    cert::CertificateChain chain{config_.local.root_certificate,
                                 responder_payload.value().icac,
                                 responder_payload.value().noc};
    cert::CertificateInfo responder_certificate;
    Status chain_status = cert::verifyCertificateChain(
        chain, crypto_, config_.local.peer_validation, &responder_certificate);
    if (!chain_status) return chain_status.error;

    Result<Bytes> tbs2 = buildSignatureTbs(sigma1_, sigma2, responder_payload.value());
    if (!tbs2) return tbs2.error();
    Status signature_status = cryptoEcdsaVerify(
        crypto_, responder_certificate.public_key, tbs2.value(),
        responder_payload.value().signature);
    if (!signature_status) return signature_status.error;

    Result<Bytes> sigma1_sigma2_hash = transcriptSha256(
        crypto_, {ByteView(sigma1_.raw), ByteView(sigma2.raw)});
    if (!sigma1_sigma2_hash) return sigma1_sigma2_hash.error();
    Result<Bytes> s3_key = deriveSigmaKey(crypto_, shared_secret_, config_.local.ipk,
                                         sigma1_sigma2_hash.value(), kSigma3KeyInfo);
    if (!s3_key) return s3_key.error();

    ProtectedCertificatePayload initiator_payload;
    initiator_payload.noc = config_.local.noc_certificate;
    initiator_payload.icac = config_.local.icac_certificate;
    Result<Bytes> tbs3 = buildSignatureTbs(sigma1_, sigma2, initiator_payload);
    if (!tbs3) return tbs3.error();
    Result<Bytes> signature3 =
        cryptoEcdsaSign(crypto_, config_.local.noc_private_key, tbs3.value());
    if (!signature3) return signature3.error();
    initiator_payload.signature = std::move(signature3.value());

    Bytes protected3 = encodeProtectedPayload(initiator_payload);
    Result<Bytes> encrypted3 = cryptoAesCcmSeal(
        crypto_, s3_key.value(), labelView(kSigma3NonceLabel), ByteView{},
        ByteView(protected3));
    if (!encrypted3) return encrypted3.error();

    Sigma3Message sigma3;
    sigma3.encrypted3 = std::move(encrypted3.value());
    sigma3.raw = encodeSigma3(sigma3);

    Result<SessionKeys> keys = deriveSessionKeys(
        crypto_, shared_secret_, config_.local.ipk, sigma1_.raw, sigma2.raw, sigma3.raw);
    if (!keys) return keys.error();

    completed_ = true;
    InitiatorCompletion completion;
    completion.sigma3 = std::move(sigma3.raw);
    completion.session_keys = keys.value();
    completion.responder_certificate = std::move(responder_certificate);
    return completion;
}

CaseResponder::CaseResponder(CryptoCallbacks& crypto, ResponderConfig config)
    : crypto_(crypto), config_(std::move(config)) {}

Result<Bytes> CaseResponder::handleSigma1(ByteView sigma1_message) {
    Status crypto_status = validateCryptoCallbacks(crypto_);
    if (!crypto_status) return crypto_status.error;
    if (pending_.has_value())
        return Result<Bytes>(ErrorCode::HandshakeState, "responder already has a pending CASE session");
    if (completed_)
        return Result<Bytes>(ErrorCode::HandshakeState, "responder handshake already completed");
    if (config_.fabrics.empty())
        return Result<Bytes>(ErrorCode::InvalidArgument, "responder has no registered fabrics");

    Result<Sigma1Message> sigma1_result = parseSigma1(sigma1_message);
    if (!sigma1_result) return sigma1_result.error();
    Sigma1Message sigma1 = std::move(sigma1_result.value());

    size_t matched_fabric = config_.fabrics.size();
    for (size_t index = 0; index < config_.fabrics.size(); ++index) {
        const LocalFabricIdentity& identity = config_.fabrics[index];
        Status identity_status = validateLocalIdentity(identity);
        if (!identity_status) return identity_status.error;

        Result<Bytes> expected_destination = computeDestinationId(
            crypto_, identity.ipk, sigma1.initiator_random, identity.root_public_key,
            identity.fabric_id, identity.node_id);
        if (!expected_destination) return expected_destination.error();
        if (constantTimeEqual(ByteView(expected_destination.value()),
                              ByteView(sigma1.destination_id))) {
            matched_fabric = index;
            break;
        }
    }

    if (matched_fabric == config_.fabrics.size())
        return Result<Bytes>(ErrorCode::CrossFabric,
                             "DestinationID matches no registered Fabric/Node context");

    const LocalFabricIdentity& identity = config_.fabrics[matched_fabric];

    Result<EcdhKeyPair> ephemeral = cryptoGenerateP256KeyPair(crypto_);
    if (!ephemeral) return ephemeral.error();

    Result<Bytes> shared =
        cryptoEcdh(crypto_, ephemeral.value().private_key,
                   sigma1.initiator_ephemeral_public_key);
    if (!shared) return shared.error();

    Result<Bytes> responder_random = cryptoRandom(crypto_, kCaseRandomLength);
    if (!responder_random) return responder_random.error();

    uint16_t responder_session_id = 0;
    Result<Bytes> session_bytes = cryptoRandom(crypto_, 2);
    if (!session_bytes) return session_bytes.error();
    responder_session_id = readLe16(session_bytes.value().data());
    if (responder_session_id == 0) responder_session_id = 1;

    Result<Bytes> sigma1_hash = cryptoSha256(crypto_, ByteView(sigma1.raw));
    if (!sigma1_hash) return sigma1_hash.error();
    Result<Bytes> s2_key = deriveSigmaKey(crypto_, shared.value(), identity.ipk,
                                         sigma1_hash.value(), kSigma2KeyInfo);
    if (!s2_key) return s2_key.error();

    Sigma2Message sigma2;
    sigma2.responder_random = std::move(responder_random.value());
    sigma2.responder_session_id = responder_session_id;
    sigma2.responder_ephemeral_public_key = ephemeral.value().public_key;

    ProtectedCertificatePayload responder_payload;
    responder_payload.noc = identity.noc_certificate;
    responder_payload.icac = identity.icac_certificate;
    Result<Bytes> tbs2 = buildSignatureTbs(sigma1, sigma2, responder_payload);
    if (!tbs2) return tbs2.error();
    Result<Bytes> signature2 =
        cryptoEcdsaSign(crypto_, identity.noc_private_key, tbs2.value());
    if (!signature2) return signature2.error();
    responder_payload.signature = std::move(signature2.value());

    Bytes protected2 = encodeProtectedPayload(responder_payload);
    Result<Bytes> encrypted2 = cryptoAesCcmSeal(
        crypto_, s2_key.value(), labelView(kSigma2NonceLabel), ByteView{},
        ByteView(protected2));
    if (!encrypted2) return encrypted2.error();

    sigma2.encrypted2 = std::move(encrypted2.value());
    sigma2.raw = encodeSigma2(sigma2);

    Result<Bytes> sigma1_sigma2_hash = transcriptSha256(
        crypto_, {ByteView(sigma1.raw), ByteView(sigma2.raw)});
    if (!sigma1_sigma2_hash) return sigma1_sigma2_hash.error();
    Result<Bytes> s3_key = deriveSigmaKey(crypto_, shared.value(), identity.ipk,
                                         sigma1_sigma2_hash.value(), kSigma3KeyInfo);
    if (!s3_key) return s3_key.error();

    PendingSession pending;
    pending.sigma1 = std::move(sigma1);
    pending.sigma2 = std::move(sigma2);
    pending.fabric_index = matched_fabric;
    pending.ephemeral = std::move(ephemeral.value());
    pending.shared_secret = std::move(shared.value());
    pending.s3_key = std::move(s3_key.value());
    pending_ = std::move(pending);
    return pending_->sigma2.raw;
}

Result<ResponderCompletion> CaseResponder::handleSigma3(ByteView sigma3_message) {
    Status crypto_status = validateCryptoCallbacks(crypto_);
    if (!crypto_status) return crypto_status.error;
    if (!pending_.has_value())
        return Result<ResponderCompletion>(ErrorCode::HandshakeState,
                                           "no pending CASE session");
    if (completed_)
        return Result<ResponderCompletion>(ErrorCode::HandshakeState,
                                           "responder handshake already completed");

    Result<Sigma3Message> sigma3_result = parseSigma3(sigma3_message);
    if (!sigma3_result) return sigma3_result.error();
    Sigma3Message sigma3 = std::move(sigma3_result.value());

    PendingSession& pending = *pending_;
    const LocalFabricIdentity& identity = config_.fabrics[pending.fabric_index];

    Result<ProtectedCertificatePayload> initiator_payload =
        openProtectedPayload(crypto_, pending.s3_key, kSigma3NonceLabel, sigma3.encrypted3);
    if (!initiator_payload) return initiator_payload.error();

    cert::CertificateChain chain{identity.root_certificate,
                                 initiator_payload.value().icac,
                                 initiator_payload.value().noc};
    cert::CertificateInfo initiator_certificate;
    Status chain_status = cert::verifyCertificateChain(
        chain, crypto_, identity.peer_validation, &initiator_certificate);
    if (!chain_status) return chain_status.error;

    Result<Bytes> tbs3 = buildSignatureTbs(pending.sigma1, pending.sigma2,
                                         initiator_payload.value());
    if (!tbs3) return tbs3.error();
    Status signature_status = cryptoEcdsaVerify(
        crypto_, initiator_certificate.public_key, tbs3.value(),
        initiator_payload.value().signature);
    if (!signature_status) return signature_status.error;

    Result<SessionKeys> keys =
        deriveSessionKeys(crypto_, pending.shared_secret, identity.ipk,
                         pending.sigma1.raw, pending.sigma2.raw, sigma3.raw);
    if (!keys) return keys.error();

    completed_ = true;
    ResponderCompletion completion;
    completion.session_keys = keys.value();
    completion.initiator_certificate = std::move(initiator_certificate);
    pending_.reset();
    return completion;
}

}  // namespace matter_case::case_proto
