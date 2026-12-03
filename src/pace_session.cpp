#include "pace/pace.hpp"

#include <algorithm>

namespace pace {

namespace {

// The injected curve provider always writes SEC1 uncompressed points into a
// stack buffer of this capacity (largest standardized EC point is ~133 bytes
// for P-521; 256 is generous).
constexpr std::size_t kMaxPointBytes = 256;
constexpr std::size_t kAesBlockBytes = 16;
constexpr std::size_t kTokenBytes = 8;

PaceError expect_single_field(const AuthData& auth, std::uint8_t expected_tag,
                             const Bytes*& value) {
    if (auth.fields.size() != 1) {
        return PaceError::AuthDataMalformed;
    }
    if (auth.fields[0].first != der::context_tag(expected_tag)) {
        return PaceError::StepOutOfOrder;
    }
    value = &auth.fields[0].second;
    return PaceError::Ok;
}

bool all_zero(const Bytes& value) {
    return std::all_of(value.begin(), value.end(),
                       [](std::uint8_t octet) { return octet == 0; });
}

}  // namespace

PcdPace::PcdPace(const PcdConfig& config, PaceError& error) : config_(config) {
    error = PaceError::Ok;

    if (config_.crypto == nullptr || !callbacks_complete(*config_.crypto)) {
        error = PaceError::CallbackMissing;
    } else if (config_.curve_coord_bytes == 0 ||
               config_.curve_coord_bytes > 128) {
        error = PaceError::InvalidArgument;
    } else if (config_.k_pi.empty()) {
        error = PaceError::InvalidArgument;
    } else {
        SuiteInfo suite = classify_pace_oid(config_.oid_content);
        if (suite.cls == SuiteInfo::Class::Forbidden3Des) {
            error = PaceError::OidDowngradeRejected;
        } else if (suite.cls != SuiteInfo::Class::Allowed128 &&
                   suite.cls != SuiteInfo::Class::Allowed192 &&
                   suite.cls != SuiteInfo::Class::Allowed256) {
            error = PaceError::OidNotWhitelisted;
        } else if (config_.k_pi.size() != suite.aes_key_bytes) {
            error = PaceError::OidKeyLengthMismatch;
        }
    }

    if (error != PaceError::Ok) {
        last_error_ = error;
        phase_ = Phase::Failed;
    }
}

PcdPace::~PcdPace() {
    zeroize();
}

Bytes PcdPace::initial_command() const {
    // Step 1 General Authenticate carries an empty canonical 7C wrapper; the
    // PICC answers with 7C{80 <encrypted nonce>}.
    return encode_auth_message({});
}

bool PcdPace::completed() const noexcept {
    return completed_;
}

bool PcdPace::failed() const noexcept {
    return phase_ == Phase::Failed;
}

PaceError PcdPace::last_error() const noexcept {
    return last_error_;
}

Bytes PcdPace::ks_enc() const {
    return completed_ ? ks_enc_ : Bytes{};
}

Bytes PcdPace::ks_mac() const {
    return completed_ ? ks_mac_ : Bytes{};
}

const Bytes& PcdPace::nonce_s() const noexcept {
    return nonce_s_;
}

const Bytes& PcdPace::oid_content() const noexcept {
    return config_.oid_content;
}

void PcdPace::wipe_secrets() noexcept {
    auto wipe = [](Bytes& buffer) {
        if (!buffer.empty()) {
            secure_zero(buffer.data(), buffer.size());
            buffer.clear();
        }
    };
    wipe(nonce_s_);
    wipe(map_sk_pcd_);
    wipe(map_pk_pcd_);
    wipe(mapped_base_);
    wipe(eph_sk_pcd_);
    wipe(eph_pk_pcd_);
    wipe(ks_enc_);
    wipe(ks_mac_);
}

void PcdPace::zeroize() noexcept {
    completed_ = false;
    phase_ = Phase::Failed;
    wipe_secrets();
}

PaceError PcdPace::fail(PaceError error) {
    last_error_ = error;
    completed_ = false;
    phase_ = Phase::Failed;
    wipe_secrets();
    return error;
}

PaceError PcdPace::random_scalar(Bytes& scalar) const {
    scalar.assign(config_.curve_coord_bytes, 0);
    if (!config_.crypto->random_bytes(scalar.data(), scalar.size(),
                                     config_.crypto->user)) {
        secure_zero(scalar.data(), scalar.size());
        scalar.clear();
        return PaceError::RandomFailed;
    }
    return PaceError::Ok;
}

PaceError PcdPace::curve_mul(const Bytes& scalar, const Bytes& base,
                             Bytes& output) const {
    if (config_.crypto == nullptr || config_.crypto->point_mul == nullptr) {
        return PaceError::CallbackMissing;
    }
    std::uint8_t buffer[kMaxPointBytes] = {};
    std::size_t output_length = 0;
    bool ok = config_.crypto->point_mul(
        scalar.data(), scalar.size(), base.data(), base.size(), buffer,
        sizeof(buffer), &output_length, config_.crypto->user);
    if (!ok) {
        return PaceError::CryptoCallbackFailed;
    }
    if (output_length > sizeof(buffer)) {
        return PaceError::CryptoCallbackFailed;
    }
    output.assign(buffer, buffer + output_length);
    secure_zero(buffer, sizeof(buffer));
    return PaceError::Ok;
}

PaceError PcdPace::curve_add(const Bytes& a, const Bytes& b,
                             Bytes& output) const {
    if (config_.crypto == nullptr || config_.crypto->point_add == nullptr) {
        return PaceError::CallbackMissing;
    }
    std::uint8_t buffer[kMaxPointBytes] = {};
    std::size_t output_length = 0;
    bool ok = config_.crypto->point_add(
        a.data(), a.size(), b.data(), b.size(), buffer, sizeof(buffer),
        &output_length, config_.crypto->user);
    if (!ok) {
        return PaceError::CryptoCallbackFailed;
    }
    if (output_length > sizeof(buffer)) {
        return PaceError::CryptoCallbackFailed;
    }
    output.assign(buffer, buffer + output_length);
    secure_zero(buffer, sizeof(buffer));
    return PaceError::Ok;
}

PaceError PcdPace::check_uncompressed_point(const Bytes& point) const {
    if (point.empty()) {
        return PaceError::PointInfinity;
    }
    // Explicit encodings of the point at infinity (empty value or a single
    // zero octet) are rejected before consulting the curve provider.
    if (point[0] == 0x00) {
        return PaceError::PointInfinity;
    }
    if (point[0] != 0x04 || point.size() < 33) {
        return PaceError::PointEncodingInvalid;
    }
    if (config_.crypto->point_check == nullptr ||
        !config_.crypto->point_check(point.data(), point.size(),
                                     config_.crypto->user)) {
        return PaceError::PointNotOnCurve;
    }
    return PaceError::Ok;
}

PaceError PcdPace::step_nonce(const AuthData& auth, Bytes& next) {
    const Bytes* encrypted_nonce = nullptr;
    PaceError error =
        expect_single_field(auth, kTagEncryptedNonce, encrypted_nonce);
    if (error != PaceError::Ok) {
        return error;
    }
    if (encrypted_nonce->size() != kAesBlockBytes) {
        return PaceError::AuthDataWrongLength;
    }

    const CryptoCallbacks& cb = *config_.crypto;
    const std::uint8_t zero_iv[kAesBlockBytes] = {};
    Bytes nonce(kAesBlockBytes, 0);
    bool decrypted = cb.aes_cbc_decrypt(
        config_.k_pi.data(), config_.k_pi.size(), zero_iv,
        encrypted_nonce->data(), encrypted_nonce->size(), nonce.data(),
        cb.user);
    if (!decrypted) {
        return PaceError::CryptoCallbackFailed;
    }
    if (all_zero(nonce)) {
        secure_zero(nonce.data(), nonce.size());
        return PaceError::NonceZero;
    }
    nonce_s_ = std::move(nonce);

    // PCD mapping key pair on the static curve generator G; its public part
    // is sent in tag 81.
    error = random_scalar(map_sk_pcd_);
    if (error != PaceError::Ok) {
        return error;
    }
    error = curve_mul(map_sk_pcd_, Bytes{}, map_pk_pcd_);
    if (error != PaceError::Ok) {
        return error;
    }
    error = check_uncompressed_point(map_pk_pcd_);
    if (error != PaceError::Ok) {
        return error;
    }

    next = encode_auth_message({AuthField{kTagMappingKeyPcd, map_pk_pcd_}});
    phase_ = Phase::AwaitMapPeer;
    return PaceError::Ok;
}

PaceError PcdPace::step_mapping(const AuthData& auth, Bytes& next) {
    const Bytes* peer_map_key = nullptr;
    PaceError error =
        expect_single_field(auth, kTagMappingKeyPicc, peer_map_key);
    if (error != PaceError::Ok) {
        return error;
    }

    // Defense-in-depth reflection check at the mapping round as well.
    if (constant_time_equal(*peer_map_key, map_pk_pcd_)) {
        return PaceError::ReflectionPublicKey;
    }
    error = check_uncompressed_point(*peer_map_key);
    if (error != PaceError::Ok) {
        return error;
    }

    // H = SK_PCD1 * PK_PICC1 (the full shared curve point for mapping).
    Bytes shared_point;
    error = curve_mul(map_sk_pcd_, *peer_map_key, shared_point);
    if (error != PaceError::Ok) {
        return error;
    }
    if (shared_point.empty()) {
        return PaceError::MappingBaseInfinity;
    }

    // G' = s * G + H (Generic Mapping).
    Bytes nonce_base;
    error = curve_mul(nonce_s_, Bytes{}, nonce_base);
    if (error != PaceError::Ok) {
        return error;
    }
    Bytes mapped_base;
    error = curve_add(nonce_base, shared_point, mapped_base);
    if (error != PaceError::Ok) {
        return error;
    }
    if (mapped_base.empty()) {
        return PaceError::MappingBaseInfinity;
    }
    error = check_uncompressed_point(mapped_base);
    if (error != PaceError::Ok) {
        return error;
    }
    mapped_base_ = std::move(mapped_base);
    secure_zero(shared_point.data(), shared_point.size());
    secure_zero(nonce_base.data(), nonce_base.size());

    // Second-round ephemeral key pair on the mapped generator G'; the public
    // part is sent in tag 83.
    error = random_scalar(eph_sk_pcd_);
    if (error != PaceError::Ok) {
        return error;
    }
    error = curve_mul(eph_sk_pcd_, mapped_base_, eph_pk_pcd_);
    if (error != PaceError::Ok) {
        return error;
    }
    error = check_uncompressed_point(eph_pk_pcd_);
    if (error != PaceError::Ok) {
        return error;
    }

    next = encode_auth_message({AuthField{kTagEphemeralKeyPcd, eph_pk_pcd_}});
    phase_ = Phase::AwaitEphPeer;
    return PaceError::Ok;
}

PaceError PcdPace::step_ephemeral(const AuthData& auth, Bytes& next) {
    const Bytes* peer_eph_key = nullptr;
    PaceError error =
        expect_single_field(auth, kTagEphemeralKeyPicc, peer_eph_key);
    if (error != PaceError::Ok) {
        return error;
    }
    error = check_uncompressed_point(*peer_eph_key);
    if (error != PaceError::Ok) {
        return error;
    }

    // Mandatory anti-reflection check: the two second-round public keys must
    // differ, otherwise the peer is echoing our own key.
    if (constant_time_equal(*peer_eph_key, eph_pk_pcd_)) {
        return PaceError::ReflectionPublicKey;
    }

    Bytes shared_point;
    error = curve_mul(eph_sk_pcd_, *peer_eph_key, shared_point);
    if (error != PaceError::Ok) {
        return error;
    }
    if (shared_point.empty() || shared_point.size() < 33 ||
        ((shared_point.size() - 1) % 2) != 0) {
        return PaceError::PointEncodingInvalid;
    }
    const std::size_t coordinate_bytes = (shared_point.size() - 1) / 2;
    Bytes shared_x(shared_point.begin() + 1,
                   shared_point.begin() + 1 + coordinate_bytes);
    secure_zero(shared_point.data(), shared_point.size());

    SuiteInfo suite = classify_pace_oid(config_.oid_content);
    error = derive_session_keys(*config_.crypto, shared_x, nonce_s_,
                                suite.aes_key_bytes, ks_enc_, ks_mac_);
    secure_zero(shared_x.data(), shared_x.size());
    if (error != PaceError::Ok) {
        return error;
    }

    // T_PCD binds the negotiated OID and the ephemeral key received from the
    // PICC (tag 84) inside the canonical 7F49 public key DO.
    Bytes token_pcd;
    error = compute_auth_token(*config_.crypto, ks_mac_, config_.oid_content,
                               *peer_eph_key, token_pcd);
    if (error != PaceError::Ok) {
        return error;
    }
    if (token_pcd.size() != kTokenBytes) {
        return PaceError::TokenLengthInvalid;
    }

    next = encode_auth_message({AuthField{kTagAuthTokenPcd, token_pcd}});
    secure_zero(token_pcd.data(), token_pcd.size());
    phase_ = Phase::AwaitTokenPeer;
    return PaceError::Ok;
}

PaceError PcdPace::step_token(const AuthData& auth, Bytes& next) {
    const Bytes* token_picc = nullptr;
    PaceError error =
        expect_single_field(auth, kTagAuthTokenPicc, token_picc);
    if (error != PaceError::Ok) {
        return error;
    }
    if (token_picc->size() != kTokenBytes) {
        return PaceError::TokenLengthInvalid;
    }

    // The PICC computed T_PICC over the 7F49 DO containing the OID and the
    // ephemeral key it received from us, i.e. our tag 83 public key.
    error = verify_auth_token(*config_.crypto, ks_mac_, config_.oid_content,
                              eph_pk_pcd_, *token_picc);
    if (error != PaceError::Ok) {
        return error;
    }

    completed_ = true;
    phase_ = Phase::Completed;

    // Handshake succeeded: keep KS_Enc/KS_MAC and the nonce for the host,
    // scrub every private scalar and intermediate group element.
    auto wipe = [](Bytes& buffer) {
        if (!buffer.empty()) {
            secure_zero(buffer.data(), buffer.size());
            buffer.clear();
        }
    };
    wipe(map_sk_pcd_);
    wipe(map_pk_pcd_);
    wipe(mapped_base_);
    wipe(eph_sk_pcd_);
    wipe(eph_pk_pcd_);

    next.clear();
    return PaceError::Ok;
}

PaceError PcdPace::process_response(const Bytes& message_7c,
                                    Bytes& next_command_7c) {
    next_command_7c.clear();

    if (phase_ == Phase::Failed) {
        return fail(PaceError::SessionFailed);
    }
    if (phase_ == Phase::Completed) {
        return PaceError::SessionCompleted;
    }

    AuthData auth;
    PaceError error = parse_auth_message(message_7c, auth);
    if (error != PaceError::Ok) {
        return fail(error);
    }

    switch (phase_) {
        case Phase::AwaitNonce:
            error = step_nonce(auth, next_command_7c);
            break;
        case Phase::AwaitMapPeer:
            error = step_mapping(auth, next_command_7c);
            break;
        case Phase::AwaitEphPeer:
            error = step_ephemeral(auth, next_command_7c);
            break;
        case Phase::AwaitTokenPeer:
            error = step_token(auth, next_command_7c);
            break;
        case Phase::Completed:
        case Phase::Failed:
            error = PaceError::SessionFailed;
            break;
    }

    if (error != PaceError::Ok) {
        return fail(error);
    }
    return PaceError::Ok;
}

}  // namespace pace
