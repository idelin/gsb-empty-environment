#include "jpake/jpake.hpp"

#include <cstring>
#include <string_view>
#include <utility>

namespace jpake {

namespace {

void append_length_prefixed(Sha256& hasher, const Bytes& value) {
    const std::uint32_t length = static_cast<std::uint32_t>(value.size());
    if (value.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw JpakeError(ErrorCode::InvalidArgument, "length-prefixed transcript value is too large");
    }
    std::uint8_t length_bytes[4] = {
        static_cast<std::uint8_t>((length >> 24) & 0xffU),
        static_cast<std::uint8_t>((length >> 16) & 0xffU),
        static_cast<std::uint8_t>((length >> 8) & 0xffU),
        static_cast<std::uint8_t>(length & 0xffU)};
    hasher.update(length_bytes, sizeof(length_bytes));
    hasher.update(value);
}

Sha256Digest schnorr_challenge(const Point& base, const Point& commitment,
                               const Point& public_key, std::string_view identity) {
    Sha256 hasher;
    append_length_prefixed(hasher, encode_uncompressed_point(base));
    append_length_prefixed(hasher, encode_uncompressed_point(commitment));
    append_length_prefixed(hasher, encode_uncompressed_point(public_key));
    const auto* identity_pointer =
        reinterpret_cast<const std::uint8_t*>(identity.data());
    const Bytes identity_bytes(identity_pointer, identity_pointer + identity.size());
    append_length_prefixed(hasher, identity_bytes);
    return hasher.finalize();
}

std::string_view identity_view(const Bytes& identity) {
    return std::string_view(reinterpret_cast<const char*>(identity.data()), identity.size());
}

}  // namespace

const char* session_state_name(SessionState state) noexcept {
    switch (state) {
        case SessionState::Init: return "INIT";
        case SessionState::Round1Sent: return "ROUND1_SENT";
        case SessionState::Round2Sent: return "ROUND2_SENT";
        case SessionState::KeyDerived: return "KEY_DERIVED";
        case SessionState::Confirmed: return "CONFIRMED";
        case SessionState::Locked: return "LOCKED";
    }
    return "UNKNOWN";
}

SchnorrProof sign_schnorr(const Point& base, const Point& public_key,
                          const U256& secret, std::string_view identity,
                          const RandomBytes& random_source) {
    if (!is_valid_curve_point(base) || !is_valid_curve_point(public_key)) {
        throw JpakeError(ErrorCode::InvalidCurvePoint, "cannot sign Schnorr proof over invalid point");
    }
    if (secret.is_zero() || compare_u256(secret, p256_n()) >= 0) {
        throw JpakeError(ErrorCode::InvalidScalar, "Schnorr secret must be in [1, n-1]");
    }

    const RandomBytes fallback(default_random_bytes);
    const RandomBytes& source = random_source ? random_source : fallback;
    const U256 nonce = random_nonce_scalar(source);
    const Point commitment = scalar_multiply(base, nonce);
    if (commitment.infinity) {
        throw JpakeError(ErrorCode::InternalError, "Schnorr commitment collapsed to infinity");
    }

    const Sha256Digest challenge_digest =
        schnorr_challenge(base, commitment, public_key, identity);
    const U256 challenge = reduce_mod_n(U256::from_bytes_be(challenge_digest));
    const U256 secret_challenge = mul_mod(secret, challenge, p256_n());
    const U256 response = sub_mod(nonce, secret_challenge, p256_n());

    SchnorrProof proof;
    proof.commitment = commitment;
    proof.response = response;
    return proof;
}

bool verify_schnorr(const Point& base, const Point& public_key,
                    const SchnorrProof& proof, std::string_view identity) {
    if (!is_valid_curve_point(base) || !is_valid_curve_point(public_key) ||
        !is_valid_curve_point(proof.commitment)) {
        return false;
    }
    if (compare_u256(proof.response, p256_n()) >= 0) {
        return false;
    }

    const Sha256Digest challenge_digest =
        schnorr_challenge(base, proof.commitment, public_key, identity);
    const U256 challenge = reduce_mod_n(U256::from_bytes_be(challenge_digest));

    const Point response_point = scalar_multiply(base, proof.response);
    const Point challenge_point = scalar_multiply(public_key, challenge);
    const Point recovered = point_add(response_point, challenge_point);
    return same_point(recovered, proof.commitment);
}

Bytes encode_schnorr_proof(const SchnorrProof& proof) {
    ByteWriter writer;
    writer.write_length_prefixed(encode_uncompressed_point(proof.commitment));
    writer.write_length_prefixed(proof.response.to_bytes_be());
    return writer.release();
}

SchnorrProof decode_schnorr_proof(ByteReader& reader) {
    SchnorrProof proof;
    const Bytes commitment_wire = reader.read_length_prefixed();
    proof.commitment = decode_uncompressed_point(commitment_wire);

    const Bytes response_wire = reader.read_length_prefixed();
    if (response_wire.size() != 32U) {
        throw JpakeError(ErrorCode::InvalidScalar, "Schnorr response must be a 32-byte scalar");
    }
    proof.response = U256::from_bytes_be(response_wire.data());
    if (compare_u256(proof.response, p256_n()) >= 0) {
        throw JpakeError(ErrorCode::InvalidScalar, "Schnorr response is not canonical modulo n");
    }
    return proof;
}

Bytes Round1Message::encode() const {
    ByteWriter writer;
    for (const Round1Entry& entry : entries) {
        writer.write_length_prefixed(encode_uncompressed_point(entry.public_point));
        writer.write_bytes(encode_schnorr_proof(entry.proof));
    }
    return writer.release();
}

Round1Message Round1Message::decode(const Bytes& wire) {
    ByteReader reader(wire);
    Round1Message message;
    for (Round1Entry& entry : message.entries) {
        const Bytes point_wire = reader.read_length_prefixed();
        entry.public_point = decode_uncompressed_point(point_wire);
        entry.proof = decode_schnorr_proof(reader);
    }
    if (!reader.eof()) {
        throw JpakeError(ErrorCode::InvalidEncoding, "trailing bytes after Round 1 message");
    }
    return message;
}

Bytes Round2Message::encode() const {
    ByteWriter writer;
    writer.write_length_prefixed(encode_uncompressed_point(public_point));
    writer.write_bytes(encode_schnorr_proof(proof));
    return writer.release();
}

Round2Message Round2Message::decode(const Bytes& wire) {
    ByteReader reader(wire);
    Round2Message message;
    const Bytes point_wire = reader.read_length_prefixed();
    message.public_point = decode_uncompressed_point(point_wire);
    message.proof = decode_schnorr_proof(reader);
    if (!reader.eof()) {
        throw JpakeError(ErrorCode::InvalidEncoding, "trailing bytes after Round 2 message");
    }
    return message;
}

Bytes ConfirmationMessage::encode() const {
    ByteWriter writer;
    writer.write_length_prefixed(tag);
    return writer.release();
}

ConfirmationMessage ConfirmationMessage::decode(const Bytes& wire) {
    ByteReader reader(wire);
    const Bytes tag_wire = reader.read_length_prefixed();
    if (tag_wire.size() != 32U) {
        throw JpakeError(ErrorCode::InvalidEncoding, "confirmation tag must be 32 bytes");
    }
    if (!reader.eof()) {
        throw JpakeError(ErrorCode::InvalidEncoding, "trailing bytes after confirmation message");
    }
    ConfirmationMessage message;
    std::memcpy(message.tag.data(), tag_wire.data(), tag_wire.size());
    return message;
}

U256 normalize_password_scalar(std::string_view password) {
    static constexpr char kDomain[] = "JPAKE-P256-SHA256-PASSWORD-SCALAR-V1";
    const std::uint32_t password_length = static_cast<std::uint32_t>(password.size());

    for (std::uint32_t counter = 0;; ++counter) {
        Sha256 hasher;
        hasher.update(reinterpret_cast<const std::uint8_t*>(kDomain),
                      sizeof(kDomain) - 1U);
        std::uint8_t length_bytes[4] = {
            static_cast<std::uint8_t>((password_length >> 24) & 0xffU),
            static_cast<std::uint8_t>((password_length >> 16) & 0xffU),
            static_cast<std::uint8_t>((password_length >> 8) & 0xffU),
            static_cast<std::uint8_t>(password_length & 0xffU)};
        hasher.update(length_bytes, sizeof(length_bytes));
        hasher.update(reinterpret_cast<const std::uint8_t*>(password.data()), password.size());
        std::uint8_t counter_bytes[4] = {
            static_cast<std::uint8_t>((counter >> 24) & 0xffU),
            static_cast<std::uint8_t>((counter >> 16) & 0xffU),
            static_cast<std::uint8_t>((counter >> 8) & 0xffU),
            static_cast<std::uint8_t>(counter & 0xffU)};
        hasher.update(counter_bytes, sizeof(counter_bytes));

        const Sha256Digest digest = hasher.finalize();
        const U256 scalar = reduce_mod_n(U256::from_bytes_be(digest));
        if (!scalar.is_zero()) {
            return scalar;
        }
    }
}

Bytes build_confirmation_message(const Bytes& sender_id, const Bytes& peer_id,
                                 const std::array<Point, 4>& transcript) {
    static constexpr char kLabel[] = "KC_1_U";
    Bytes message;
    message.reserve(sizeof(kLabel) - 1U + sender_id.size() + peer_id.size() + 4U * 65U);
    message.insert(message.end(), kLabel, kLabel + sizeof(kLabel) - 1U);
    message.insert(message.end(), sender_id.begin(), sender_id.end());
    message.insert(message.end(), peer_id.begin(), peer_id.end());
    for (const Point& point : transcript) {
        const Bytes encoded = encode_uncompressed_point(point);
        message.insert(message.end(), encoded.begin(), encoded.end());
    }
    return message;
}

Session::Session(SessionConfig config) {
    role_ = config.role;
    if (config.local_id.empty() || config.peer_id.empty()) {
        throw JpakeError(ErrorCode::InvalidArgument, "local and peer identities must be non-empty");
    }
    if (config.local_id == config.peer_id) {
        throw JpakeError(ErrorCode::IdentityMismatch,
                         "local and peer identities must be different to prevent reflection");
    }
    if (config.password.empty()) {
        throw JpakeError(ErrorCode::InvalidArgument, "password must be non-empty");
    }

    local_id_.assign(config.local_id.begin(), config.local_id.end());
    peer_id_.assign(config.peer_id.begin(), config.peer_id.end());
    password_scalar_ = normalize_password_scalar(config.password);
    random_source_ = config.random_source
                         ? std::move(config.random_source)
                         : RandomBytes(default_random_bytes);
}

Session::~Session() {
    wipe_all_secret_material();
}

SessionState Session::state() const noexcept { return state_; }

ErrorCode Session::error_code() const noexcept { return error_code_; }

const std::string& Session::error_message() const noexcept { return error_message_; }

void Session::lock_from_failure(const JpakeError& error) noexcept {
    state_ = SessionState::Locked;
    error_code_ = error.code();
    error_message_ = error.what();
    wipe_all_secret_material();
}

void Session::clear_private_scalars() noexcept {
    password_scalar_.clear();
    local_first_scalar_.clear();
    local_second_scalar_.clear();
    local_round2_scalar_.clear();
}

void Session::erase_key_material() noexcept {
    secure_zero(session_key_material_.data(), session_key_material_.size());
    session_key_material_.fill(0);
    secure_zero(confirmation_key_.data(), confirmation_key_.size());
    confirmation_key_.fill(0);
    secure_zero(outbound_confirmation_tag_.data(), outbound_confirmation_tag_.size());
    outbound_confirmation_tag_.fill(0);
}

void Session::wipe_all_secret_material() noexcept {
    clear_private_scalars();
    erase_key_material();
    for (Point& point : transcript_points_) {
        point.x.clear();
        point.y.clear();
        point.infinity = true;
    }
    initiator_base_.x.clear();
    initiator_base_.y.clear();
    initiator_base_.infinity = true;
    responder_base_.x.clear();
    responder_base_.y.clear();
    responder_base_.infinity = true;
    local_base_.x.clear();
    local_base_.y.clear();
    local_base_.infinity = true;
    peer_base_.x.clear();
    peer_base_.y.clear();
    peer_base_.infinity = true;
}

Bytes Session::create_round1() {
    if (state_ == SessionState::Locked) {
        throw JpakeError(ErrorCode::Locked, "session is locked");
    }
    if (state_ != SessionState::Init) {
        throw JpakeError(ErrorCode::InvalidState, "Round 1 can only be created from INIT");
    }

    try {
        local_first_scalar_ = random_scalar_below(p256_n(), random_source_);
        const Point first_public = scalar_multiply(p256_generator(), local_first_scalar_);
        const SchnorrProof first_proof = sign_schnorr(
            p256_generator(), first_public, local_first_scalar_,
            identity_view(local_id_), random_source_);

        local_second_scalar_ = random_scalar_below(p256_n(), random_source_);
        const Point second_public = scalar_multiply(p256_generator(), local_second_scalar_);
        const SchnorrProof second_proof = sign_schnorr(
            p256_generator(), second_public, local_second_scalar_,
            identity_view(local_id_), random_source_);

        Round1Message message;
        message.entries[0] = {first_public, first_proof};
        message.entries[1] = {second_public, second_proof};

        if (role_ == Role::Initiator) {
            transcript_points_[0] = first_public;
            transcript_points_[1] = second_public;
        } else {
            transcript_points_[2] = first_public;
            transcript_points_[3] = second_public;
        }

        state_ = SessionState::Round1Sent;
        return message.encode();
    } catch (const JpakeError& error) {
        lock_from_failure(error);
        throw;
    } catch (const std::exception& error) {
        const JpakeError wrapped(ErrorCode::InternalError, error.what());
        lock_from_failure(wrapped);
        throw wrapped;
    }
}

void Session::receive_round1(const Bytes& wire) {
    if (state_ == SessionState::Locked) {
        throw JpakeError(ErrorCode::Locked, "session is locked");
    }
    if (state_ != SessionState::Round1Sent) {
        throw JpakeError(ErrorCode::InvalidState,
                         "Round 1 can only be received after creating local Round 1");
    }

    try {
        const Round1Message message = Round1Message::decode(wire);
        const std::string_view peer_identity = identity_view(peer_id_);

        for (const Round1Entry& entry : message.entries) {
            if (!verify_schnorr(p256_generator(), entry.public_point, entry.proof,
                                peer_identity)) {
                throw JpakeError(ErrorCode::InvalidProof,
                                 "Round 1 Schnorr proof identity/base binding failed");
            }
        }

        if (role_ == Role::Initiator) {
            transcript_points_[2] = message.entries[0].public_point;  // G3
            transcript_points_[3] = message.entries[1].public_point;  // G4
        } else {
            transcript_points_[0] = message.entries[0].public_point;  // G1
            transcript_points_[1] = message.entries[1].public_point;  // G2
        }

        const Point initiator_base =
            point_add(point_add(transcript_points_[0], transcript_points_[2]),
                      transcript_points_[3]);
        const Point responder_base =
            point_add(point_add(transcript_points_[2], transcript_points_[0]),
                      transcript_points_[1]);

        if (initiator_base.infinity || responder_base.infinity ||
            !is_valid_curve_point(initiator_base) || !is_valid_curve_point(responder_base)) {
            throw JpakeError(ErrorCode::DegenerateGenerator,
                             "derived J-PAKE generator collapsed to infinity");
        }

        initiator_base_ = initiator_base;
        responder_base_ = responder_base;
        local_base_ = role_ == Role::Initiator ? initiator_base : responder_base;
        peer_base_ = role_ == Role::Initiator ? responder_base : initiator_base;
        has_peer_round1_ = true;
    } catch (const JpakeError& error) {
        lock_from_failure(error);
        throw;
    } catch (const std::exception& error) {
        const JpakeError wrapped(ErrorCode::InternalError, error.what());
        lock_from_failure(wrapped);
        throw wrapped;
    }
}

Bytes Session::create_round2() {
    if (state_ == SessionState::Locked) {
        throw JpakeError(ErrorCode::Locked, "session is locked");
    }
    if (state_ != SessionState::Round1Sent || !has_peer_round1_) {
        throw JpakeError(ErrorCode::InvalidState,
                         "Round 2 requires validated peer Round 1 data");
    }

    try {
        local_round2_scalar_ =
            mul_mod(local_second_scalar_, password_scalar_, p256_n());
        if (local_round2_scalar_.is_zero()) {
            throw JpakeError(ErrorCode::InvalidScalar,
                             "password-scaled Round 2 scalar is zero");
        }

        const Point public_point = scalar_multiply(local_base_, local_round2_scalar_);
        if (public_point.infinity || !is_valid_curve_point(public_point)) {
            throw JpakeError(ErrorCode::DegenerateGenerator,
                             "Round 2 public point collapsed to infinity");
        }

        const SchnorrProof proof = sign_schnorr(
            local_base_, public_point, local_round2_scalar_,
            identity_view(local_id_), random_source_);

        Round2Message message;
        message.public_point = public_point;
        message.proof = proof;
        state_ = SessionState::Round2Sent;
        return message.encode();
    } catch (const JpakeError& error) {
        lock_from_failure(error);
        throw;
    } catch (const std::exception& error) {
        const JpakeError wrapped(ErrorCode::InternalError, error.what());
        lock_from_failure(wrapped);
        throw wrapped;
    }
}

void Session::receive_round2(const Bytes& wire) {
    if (state_ == SessionState::Locked) {
        throw JpakeError(ErrorCode::Locked, "session is locked");
    }
    if (state_ != SessionState::Round2Sent) {
        throw JpakeError(ErrorCode::InvalidState,
                         "Round 2 can only be received after creating local Round 2");
    }

    try {
        const Round2Message message = Round2Message::decode(wire);
        if (!verify_schnorr(peer_base_, message.public_point, message.proof,
                            identity_view(peer_id_))) {
            throw JpakeError(ErrorCode::InvalidProof,
                             "Round 2 Schnorr base/identity binding failed");
        }

        const Point& password_mask_point =
            role_ == Role::Initiator ? transcript_points_[3] : transcript_points_[1];
        const Point password_mask =
            scalar_multiply(password_mask_point, local_round2_scalar_);
        Point difference = point_subtract(message.public_point, password_mask);
        if (difference.infinity) {
            difference.x.clear();
            difference.y.clear();
            throw JpakeError(ErrorCode::DegenerateGenerator,
                             "J-PAKE shared-point difference collapsed to infinity");
        }

        Point shared_point = scalar_multiply(difference, local_second_scalar_);
        if (shared_point.infinity || !is_valid_curve_point(shared_point)) {
            shared_point.x.clear();
            shared_point.y.clear();
            difference.x.clear();
            difference.y.clear();
            throw JpakeError(ErrorCode::DegenerateGenerator,
                             "J-PAKE shared key point collapsed to identity");
        }

        const FixedBytes<32> shared_x = shared_point.x.to_bytes_be();
        const Sha256Digest shared_key = Sha256::digest(shared_x.data(), shared_x.size());
        Bytes confirmation_input;
        confirmation_input.reserve(shared_key.size() + 8U);
        confirmation_input.insert(confirmation_input.end(), shared_key.begin(), shared_key.end());
        constexpr std::string_view confirmation_domain = "JPAKE_KC";
        confirmation_input.insert(confirmation_input.end(),
                                  confirmation_domain.begin(), confirmation_domain.end());
        const Sha256Digest confirmation_key = Sha256::digest(confirmation_input);

        session_key_material_ = shared_key;
        confirmation_key_ = confirmation_key;
        state_ = SessionState::KeyDerived;

        shared_point.x.clear();
        shared_point.y.clear();
        shared_point.infinity = true;
        difference.x.clear();
        difference.y.clear();
        difference.infinity = true;
        clear_private_scalars();
    } catch (const JpakeError& error) {
        lock_from_failure(error);
        throw;
    } catch (const std::exception& error) {
        const JpakeError wrapped(ErrorCode::InternalError, error.what());
        lock_from_failure(wrapped);
        throw wrapped;
    }
}

Bytes Session::create_confirmation() {
    if (state_ == SessionState::Locked) {
        throw JpakeError(ErrorCode::Locked, "session is locked");
    }
    if (state_ != SessionState::KeyDerived) {
        throw JpakeError(ErrorCode::InvalidState,
                         "confirmation can only be created after key derivation");
    }

    try {
        const Bytes transcript =
            build_confirmation_message(local_id_, peer_id_, transcript_points_);
        outbound_confirmation_tag_ = hmac_sha256(confirmation_key_, transcript);
        has_outbound_confirmation_ = true;
        ConfirmationMessage message;
        message.tag = outbound_confirmation_tag_;
        return message.encode();
    } catch (const JpakeError& error) {
        lock_from_failure(error);
        throw;
    } catch (const std::exception& error) {
        const JpakeError wrapped(ErrorCode::InternalError, error.what());
        lock_from_failure(wrapped);
        throw wrapped;
    }
}

void Session::receive_confirmation(const Bytes& wire) {
    if (state_ == SessionState::Locked) {
        throw JpakeError(ErrorCode::Locked, "session is locked");
    }
    if (state_ != SessionState::KeyDerived) {
        throw JpakeError(ErrorCode::InvalidState,
                         "peer confirmation can only be verified in KEY_DERIVED");
    }

    try {
        const ConfirmationMessage message = ConfirmationMessage::decode(wire);
        const Bytes expected_message =
            build_confirmation_message(peer_id_, local_id_, transcript_points_);
        const HmacSha256Tag expected_tag = hmac_sha256(confirmation_key_, expected_message);

        if (!constant_time_equal(message.tag, expected_tag)) {
            throw JpakeError(ErrorCode::ConfirmationMismatch,
                             "peer key confirmation HMAC verification failed");
        }

        state_ = SessionState::Confirmed;
        secure_zero(confirmation_key_.data(), confirmation_key_.size());
        confirmation_key_.fill(0);
        secure_zero(outbound_confirmation_tag_.data(), outbound_confirmation_tag_.size());
        outbound_confirmation_tag_.fill(0);
        has_outbound_confirmation_ = false;
        for (Point& point : transcript_points_) {
            point.x.clear();
            point.y.clear();
            point.infinity = true;
        }
    } catch (const JpakeError& error) {
        lock_from_failure(error);
        throw;
    } catch (const std::exception& error) {
        const JpakeError wrapped(ErrorCode::InternalError, error.what());
        lock_from_failure(wrapped);
        throw wrapped;
    }
}

Sha256Digest Session::session_key() const {
    if (state_ == SessionState::Locked) {
        throw JpakeError(ErrorCode::Locked, "session is locked and key material was erased");
    }
    if (state_ != SessionState::Confirmed) {
        throw JpakeError(ErrorCode::NotConfirmed,
                         "final session key is unavailable before mutual confirmation");
    }
    return session_key_material_;
}

void Session::abort() noexcept {
    state_ = SessionState::Locked;
    error_code_ = ErrorCode::Locked;
    error_message_ = "session aborted by host";
    wipe_all_secret_material();
}

}  // namespace jpake
