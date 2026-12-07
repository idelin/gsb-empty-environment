#include "cbke/session.hpp"

#include <cstring>

namespace cbke {

namespace cbke_wire {

namespace {

Result<Bytes> encode_exchange_message(std::uint16_t suite, const Bytes& certificate,
                                    const p256::AffinePoint& ephemeral) {
    if (certificate.empty() || certificate.size() > 0xffffu) {
        return Error::InvalidEncoding;
    }
    Bytes point = p256::encode_uncompressed(ephemeral);
    if (point.size() != p256::UNCOMPRESSED_POINT_BYTES) {
        return Error::BadPointEncoding;
    }

    Bytes wire;
    wire.reserve(4 + certificate.size() + point.size());
    append_be16(wire, suite);
    append_be16(wire, static_cast<std::uint16_t>(certificate.size()));
    append_bytes(wire, certificate.data(), certificate.size());
    append_bytes(wire, point.data(), point.size());
    return wire;
}

Result<std::pair<std::uint16_t, std::pair<Bytes, p256::AffinePoint>>>
decode_exchange_message(const Bytes& wire) {
    if (wire.size() < 4) {
        return Error::InvalidEncoding;
    }
    std::uint16_t suite = load_be16(wire.data());
    std::uint16_t certificate_length = load_be16(wire.data() + 2);
    std::size_t expected = 4 + certificate_length + p256::UNCOMPRESSED_POINT_BYTES;
    if (wire.size() != expected) {
        return Error::InvalidEncoding;
    }

    Bytes certificate(wire.begin() + 4,
                      wire.begin() + 4 + certificate_length);
    const std::uint8_t* point_bytes = wire.data() + 4 + certificate_length;
    Result<p256::AffinePoint> ephemeral =
        p256::decode_point(point_bytes, p256::UNCOMPRESSED_POINT_BYTES);
    if (!ephemeral.ok()) {
        return ephemeral.error();
    }
    return std::make_pair(suite,
                          std::make_pair(std::move(certificate), ephemeral.value()));
}

} // namespace

Bytes frame_message(WireType type, const Bytes& payload) {
    Bytes frame;
    frame.reserve(3 + payload.size());
    append_u8(frame, static_cast<std::uint8_t>(type));
    append_be16(frame, static_cast<std::uint16_t>(payload.size()));
    append_bytes(frame, payload.data(), payload.size());
    return frame;
}

Result<FramedMessage> unframe_message(const Bytes& wire) {
    if (wire.size() < 3) {
        return Error::InvalidEncoding;
    }
    FramedMessage message;
    message.type = static_cast<WireType>(wire[0]);
    std::uint16_t payload_length = load_be16(wire.data() + 1);
    if (wire.size() != 3 + payload_length) {
        return Error::InvalidEncoding;
    }
    message.payload.assign(wire.begin() + 3, wire.end());
    return message;
}

Result<Bytes> encode_initiate(const InitiateMessage& message) {
    return encode_exchange_message(message.suite, message.certificate,
                                   message.ephemeral);
}

Result<InitiateMessage> decode_initiate(const Bytes& wire) {
    auto decoded = decode_exchange_message(wire);
    if (!decoded.ok()) {
        return decoded.error();
    }
    InitiateMessage message;
    message.suite = decoded.value().first;
    message.certificate = std::move(decoded.value().second.first);
    message.ephemeral = decoded.value().second.second;
    return message;
}

Result<Bytes> encode_ephemeral(const EphemeralMessage& message) {
    return encode_exchange_message(message.suite, message.certificate,
                                   message.ephemeral);
}

Result<EphemeralMessage> decode_ephemeral(const Bytes& wire) {
    auto decoded = decode_exchange_message(wire);
    if (!decoded.ok()) {
        return decoded.error();
    }
    EphemeralMessage message;
    message.suite = decoded.value().first;
    message.certificate = std::move(decoded.value().second.first);
    message.ephemeral = decoded.value().second.second;
    return message;
}

Bytes encode_confirm(const Bytes& mac32) {
    return mac32;
}

Result<Bytes> decode_confirm(const Bytes& wire) {
    if (wire.size() != ecmqv::CONFIRM_MAC_BYTES) {
        return Error::InvalidEncoding;
    }
    return wire;
}

} // namespace cbke_wire

Result<CbkeEndpoint> CbkeEndpoint::create(EndpointConfig config) {
    if (config.trust == nullptr) {
        return Error::InvalidConfiguration;
    }
    if (config.own_certificate.size() < ecqv::FIXED_HEADER_BYTES) {
        return Error::BadCertificate;
    }
    if (!p256::scalar_is_valid(config.static_private)) {
        return Error::InvalidConfiguration;
    }

    CbkeEndpoint endpoint;
    endpoint.config_ = std::move(config);

    Result<ecqv::EcqvCertificate> parsed =
        ecqv::parse_certificate(endpoint.config_.own_certificate);
    if (!parsed.ok()) {
        return parsed.error();
    }
    endpoint.own_certificate_ = parsed.value();

    ecqv::VerifyOptions options;
    options.now_seconds = endpoint.config_.now_seconds;
    options.enforce_validity = endpoint.config_.now_seconds != 0;

    Result<ecqv::VerifiedCertificate> verified = ecqv::verify_certificate(
        endpoint.own_certificate_, *endpoint.config_.trust,
        endpoint.config_.revocation, options);
    if (!verified.ok()) {
        return verified.error();
    }
    endpoint.self_public_ = verified.value().subject_public;

    p256::AffinePoint static_public =
        p256::scalar_mul(p256::generator(),
                         endpoint.config_.static_private.be.data());
    if (static_public != endpoint.self_public_) {
        return Error::IdentityMismatch;
    }

    endpoint.state_ = CbkeState::Idle;
    return endpoint;
}

Status CbkeEndpoint::fail(Error error) {
    error_ = error;
    state_ = CbkeState::Failed;
    return error;
}

p256::Scalar CbkeEndpoint::generate_ephemeral_scalar() const {
    for (int attempt = 0; attempt < 16; ++attempt) {
        std::uint8_t buffer[32];
        if (config_.rng) {
            config_.rng(buffer, sizeof(buffer));
        } else {
            random_bytes(buffer, sizeof(buffer));
        }
        p256::Scalar scalar = p256::scalar_from_bytes(buffer);
        if (p256::scalar_is_valid(scalar)) {
            return scalar;
        }
    }
    return p256::scalar_from_u64(1); // unreachable for a sane CSPRNG
}

Result<Bytes> CbkeEndpoint::produce_initiate(const p256::Scalar& ephemeral_private) {
    if (config_.role != Role::Initiator || state_ != CbkeState::Idle) {
        return Error::StateViolation;
    }
    if (!p256::scalar_is_valid(ephemeral_private)) {
        return Error::InvalidConfiguration;
    }

    self_eph_private_ = ephemeral_private;
    self_eph_public_ =
        p256::scalar_mul(p256::generator(), ephemeral_private.be.data());
    has_self_eph_ = true;

    cbke_wire::InitiateMessage message;
    message.suite = config_.suite;
    message.certificate = config_.own_certificate;
    message.ephemeral = self_eph_public_;

    Result<Bytes> wire = cbke_wire::encode_initiate(message);
    if (!wire.ok()) {
        return fail(wire.error());
    }
    state_ = CbkeState::InitiateSent;
    error_ = Error::Ok;
    return wire.value();
}

Result<Bytes> CbkeEndpoint::build_initiate() {
    return produce_initiate(generate_ephemeral_scalar());
}

Result<Bytes> CbkeEndpoint::build_initiate_with_ephemeral(
    const p256::Scalar& ephemeral_private) {
    return produce_initiate(ephemeral_private);
}

Status CbkeEndpoint::ingest_peer(const Bytes& certificate_wire,
                                  const p256::AffinePoint& ephemeral,
                                  bool check_reflection) {
    if (ephemeral.infinity) {
        return Error::PointAtInfinity;
    }

    ecqv::VerifyOptions options;
    options.now_seconds = config_.now_seconds;
    options.enforce_validity = config_.now_seconds != 0;

    Result<ecqv::VerifiedCertificate> verified = ecqv::verify_certificate(
        certificate_wire, *config_.trust, config_.revocation, options);
    if (!verified.ok()) {
        return verified.error();
    }

    peer_certificate_wire_ = certificate_wire;
    peer_eui_ = verified.value().certificate.subject_eui;
    peer_public_ = verified.value().subject_public;
    peer_eph_public_ = ephemeral;

    if (check_reflection && has_self_eph_ && ephemeral == self_eph_public_) {
        return Error::ReflectionAttack;
    }
    return Error::Ok;
}

Status CbkeEndpoint::handle_initiate(const Bytes& wire) {
    if (config_.role != Role::Responder || state_ != CbkeState::Idle) {
        return fail(Error::StateViolation);
    }

    Result<cbke_wire::InitiateMessage> message = cbke_wire::decode_initiate(wire);
    if (!message.ok()) {
        return fail(message.error());
    }
    if (message.value().suite != config_.suite) {
        return fail(Error::UnsupportedSuite);
    }

    Status status = ingest_peer(message.value().certificate,
                                message.value().ephemeral, false);
    if (status != Error::Ok) {
        return fail(status);
    }

    state_ = CbkeState::InitiateReceived;
    error_ = Error::Ok;
    return Error::Ok;
}

Result<Bytes> CbkeEndpoint::produce_ephemeral(const p256::Scalar& ephemeral_private) {
    if (config_.role != Role::Responder ||
        state_ != CbkeState::InitiateReceived) {
        return Error::StateViolation;
    }
    if (!p256::scalar_is_valid(ephemeral_private)) {
        return Error::InvalidConfiguration;
    }

    self_eph_private_ = ephemeral_private;
    self_eph_public_ =
        p256::scalar_mul(p256::generator(), ephemeral_private.be.data());
    has_self_eph_ = true;

    Status key_status = derive_session_keys();
    if (key_status != Error::Ok) {
        return fail(key_status);
    }

    cbke_wire::EphemeralMessage message;
    message.suite = config_.suite;
    message.certificate = config_.own_certificate;
    message.ephemeral = self_eph_public_;

    Result<Bytes> wire = cbke_wire::encode_ephemeral(message);
    if (!wire.ok()) {
        return fail(wire.error());
    }
    state_ = CbkeState::EphemeralSent;
    error_ = Error::Ok;
    return wire.value();
}

Result<Bytes> CbkeEndpoint::build_ephemeral() {
    return produce_ephemeral(generate_ephemeral_scalar());
}

Result<Bytes> CbkeEndpoint::build_ephemeral_with_ephemeral(
    const p256::Scalar& ephemeral_private) {
    return produce_ephemeral(ephemeral_private);
}

Status CbkeEndpoint::derive_session_keys() {
    ecmqv::Transcript transcript;
    if (config_.role == Role::Initiator) {
        transcript.initiator_eui = own_certificate_.subject_eui;
        transcript.responder_eui = peer_eui_;
        transcript.ephemeral_initiator = self_eph_public_;
        transcript.ephemeral_responder = peer_eph_public_;
        transcript.certificate_initiator = config_.own_certificate;
        transcript.certificate_responder = peer_certificate_wire_;
    } else {
        transcript.initiator_eui = peer_eui_;
        transcript.responder_eui = own_certificate_.subject_eui;
        transcript.ephemeral_initiator = peer_eph_public_;
        transcript.ephemeral_responder = self_eph_public_;
        transcript.certificate_initiator = peer_certificate_wire_;
        transcript.certificate_responder = config_.own_certificate;
    }
    transcript_ = ecmqv::build_transcript(transcript);

    Result<Bytes> shared = ecmqv::shared_secret(
        self_eph_private_, config_.static_private, self_eph_public_,
        peer_eph_public_, peer_public_);
    if (!shared.ok()) {
        return shared.error();
    }
    z_ = shared.value();

    Result<ecmqv::KeyMaterial> keys = ecmqv::derive_keys(z_, transcript_);
    if (!keys.ok()) {
        return keys.error();
    }
    keys_ = keys.value();
    return Error::Ok;
}

Result<Bytes> CbkeEndpoint::handle_ephemeral(const Bytes& wire) {
    if (config_.role != Role::Initiator || state_ != CbkeState::InitiateSent) {
        return Error::StateViolation;
    }

    Result<cbke_wire::EphemeralMessage> message = cbke_wire::decode_ephemeral(wire);
    if (!message.ok()) {
        return fail(message.error());
    }
    if (message.value().suite != config_.suite) {
        return fail(Error::UnsupportedSuite);
    }

    Status ingest_status = ingest_peer(message.value().certificate,
                                       message.value().ephemeral, true);
    if (ingest_status != Error::Ok) {
        return fail(ingest_status);
    }

    Status key_status = derive_session_keys();
    if (key_status != Error::Ok) {
        return fail(key_status);
    }

    mac_u_ = ecmqv::compute_confirmation_mac(
        keys_.mac_key, transcript_, ecmqv::Direction::InitiatorToResponder);

    Bytes confirm = cbke_wire::encode_confirm(mac_u_);
    state_ = CbkeState::ConfirmUSent;
    error_ = Error::Ok;
    return confirm;
}

Result<Bytes> CbkeEndpoint::handle_confirm_u(const Bytes& wire) {
    if (config_.role != Role::Responder || state_ != CbkeState::EphemeralSent) {
        return Error::StateViolation;
    }

    Result<Bytes> tag = cbke_wire::decode_confirm(wire);
    if (!tag.ok()) {
        return fail(tag.error());
    }

    Bytes expected_u = ecmqv::compute_confirmation_mac(
        keys_.mac_key, transcript_, ecmqv::Direction::InitiatorToResponder);
    if (!ct_equal(expected_u, tag.value())) {
        return fail(Error::MacVerificationFailed);
    }

    mac_v_ = ecmqv::compute_confirmation_mac(
        keys_.mac_key, transcript_, ecmqv::Direction::ResponderToInitiator);

    Bytes confirm_v = cbke_wire::encode_confirm(mac_v_);
    state_ = CbkeState::Established;
    error_ = Error::Ok;
    return confirm_v;
}

Status CbkeEndpoint::handle_confirm_v(const Bytes& wire) {
    if (config_.role != Role::Initiator ||
        state_ != CbkeState::ConfirmUSent) {
        return fail(Error::StateViolation);
    }

    Result<Bytes> tag = cbke_wire::decode_confirm(wire);
    if (!tag.ok()) {
        return fail(tag.error());
    }

    if (!ecmqv::verify_confirmation_mac(
            keys_.mac_key, transcript_,
            ecmqv::Direction::ResponderToInitiator, tag.value())) {
        return fail(Error::MacVerificationFailed);
    }

    state_ = CbkeState::Established;
    error_ = Error::Ok;
    return Error::Ok;
}

Result<ecmqv::KeyMaterial> CbkeEndpoint::key_material() const {
    if (state_ != CbkeState::Established) {
        return Error::StateViolation;
    }
    return keys_;
}

Result<HandshakeOutcome> run_handshake(const HandshakeConfig& config) {
    Result<CbkeEndpoint> initiator = CbkeEndpoint::create(config.initiator);
    if (!initiator.ok()) {
        return initiator.error();
    }
    Result<CbkeEndpoint> responder = CbkeEndpoint::create(config.responder);
    if (!responder.ok()) {
        return responder.error();
    }

    Result<Bytes> initiate =
        initiator.value().build_initiate_with_ephemeral(config.initiator_ephemeral);
    if (!initiate.ok()) {
        return initiate.error();
    }
    Status status = responder.value().handle_initiate(initiate.value());
    if (status != Error::Ok) {
        return status;
    }

    Result<Bytes> ephemeral =
        responder.value().build_ephemeral_with_ephemeral(config.responder_ephemeral);
    if (!ephemeral.ok()) {
        return ephemeral.error();
    }

    Result<Bytes> confirm_u = initiator.value().handle_ephemeral(ephemeral.value());
    if (!confirm_u.ok()) {
        return confirm_u.error();
    }

    Result<Bytes> confirm_v = responder.value().handle_confirm_u(confirm_u.value());
    if (!confirm_v.ok()) {
        return confirm_v.error();
    }

    status = initiator.value().handle_confirm_v(confirm_v.value());
    if (status != Error::Ok) {
        return status;
    }

    Result<ecmqv::KeyMaterial> i_keys = initiator.value().key_material();
    Result<ecmqv::KeyMaterial> r_keys = responder.value().key_material();
    if (!i_keys.ok() || !r_keys.ok()) {
        return Error::StateViolation;
    }

    HandshakeOutcome outcome;
    outcome.initiate_wire = std::move(initiate.value());
    outcome.ephemeral_wire = std::move(ephemeral.value());
    outcome.confirm_u_wire = std::move(confirm_u.value());
    outcome.confirm_v_wire = std::move(confirm_v.value());
    outcome.initiator_keys = std::move(i_keys.value());
    outcome.responder_keys = std::move(r_keys.value());
    outcome.initiator_mac_u = initiator.value().mac_u();
    outcome.responder_mac_v = responder.value().mac_v();
    return outcome;
}

} // namespace cbke
