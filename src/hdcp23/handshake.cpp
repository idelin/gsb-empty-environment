#include "hdcp23/handshake.hpp"

#include <algorithm>
#include <random>
#include <utility>

namespace hdcp23 {

namespace {
constexpr std::int64_t kLcWindowMilliseconds = 20;
}  // namespace

RandomSource make_default_random_source() {
    return [](std::uint8_t* output, std::size_t length) {
        static std::mt19937_64 rng([]() -> std::uint64_t {
            std::random_device device;
            std::uint64_t seed = static_cast<std::uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count());
            seed ^= (static_cast<std::uint64_t>(device()) << 32) |
                    static_cast<std::uint64_t>(device());
            return seed;
        }());
        std::uniform_int_distribution<unsigned int> distribution(0, 255);
        for (std::size_t i = 0; i < length; ++i) {
            output[i] = static_cast<std::uint8_t>(distribution(rng));
        }
    };
}

HandshakeEngine::HandshakeEngine(CertificateVerifier certificate_verifier,
                                 SrmStore& srm_store, Clock* clock,
                                 RandomSource random_source,
                                 std::shared_ptr<LcCircuitBreaker> circuit_breaker)
    : certificate_verifier_(std::move(certificate_verifier)),
      srm_store_(srm_store),
      injected_clock_(clock),
      random_source_(std::move(random_source)),
      circuit_breaker_(std::move(circuit_breaker)) {
    if (injected_clock_ == nullptr) {
        owned_clock_ = std::make_unique<SystemClock>();
        injected_clock_ = owned_clock_.get();
    }
    if (!random_source_) {
        random_source_ = make_default_random_source();
    }
    if (!circuit_breaker_) {
        circuit_breaker_ = std::make_shared<LcCircuitBreaker>();
    }
}

HandshakeEngine::~HandshakeEngine() {
    wipe_all_secrets();
}

Status HandshakeEngine::fail(ErrorCode code, std::string message) {
    wipe_all_secrets();
    state_ = HandshakeState::Failed;
    return Status::failure(code, std::move(message));
}

HandshakePhase HandshakeEngine::phase() const noexcept {
    switch (state_) {
        case HandshakeState::Idle:
            return HandshakePhase::Idle;
        case HandshakeState::AkeInitSent:
        case HandshakeState::KmMessageSent:
        case HandshakeState::AkeComplete:
            return HandshakePhase::Ake;
        case HandshakeState::LcInitSent:
        case HandshakeState::LcVerified:
            return HandshakePhase::Lc;
        case HandshakeState::SkeSent:
            return HandshakePhase::Ske;
        case HandshakeState::Authenticated:
            return HandshakePhase::Authenticated;
        case HandshakeState::Failed:
            return HandshakePhase::Failed;
    }
    return HandshakePhase::Failed;
}

void HandshakeEngine::reset() {
    wipe_all_secrets();
    state_ = HandshakeState::Idle;

    r_tx_ = 0;
    tx_caps_ = kDefaultTxCapabilities;
    receiver_id_.fill(0);
    certificate_ = DeviceCertificate{};
    r_rx_ = 0;
    rx_caps_.fill(0);
    r_n_ = 0;
    lc_start_millis_ = 0;
}

void HandshakeEngine::reset_circuit_breaker() {
    circuit_breaker_->reset();
}

Status HandshakeEngine::start_ake(AkeInit& outbound, const Capabilities& tx_caps) {
    if (state_ != HandshakeState::Idle) {
        return Status::failure(ErrorCode::InvalidState, "AKE_Init requires Idle state");
    }
    if (circuit_breaker_->open()) {
        return Status::failure(ErrorCode::CircuitOpen, "LC failure circuit is open");
    }

    Random64 r_tx_bytes{};
    try {
        generate_random(r_tx_bytes.data(), r_tx_bytes.size());
    } catch (const std::exception& error) {
        return fail(ErrorCode::RandomSourceFailed, error.what());
    }

    r_tx_ = random64_to_u64(r_tx_bytes);
    tx_caps_ = tx_caps;
    outbound.r_tx = r_tx_;
    outbound.tx_caps = tx_caps_;
    state_ = HandshakeState::AkeInitSent;
    return Status::success();
}

Status HandshakeEngine::process_cert_no_stored(
    const AkeSendCert& message, const KmEncryptor& km_encryptor,
    AkeNoStoredKm& outbound) {
    if (state_ != HandshakeState::AkeInitSent) {
        return Status::failure(ErrorCode::InvalidState,
                               "AKE_Send_Cert requires AKE_InitSent state");
    }
    if (!km_encryptor) {
        return Status::failure(ErrorCode::CryptoCallbackFailed,
                                "KM encryptor callback is missing");
    }

    Status validation = validate_receiver(message);
    if (!validation.ok()) {
        return validation;
    }

    receiver_id_ = message.receiver_id;
    certificate_ = message.certificate;
    r_rx_ = message.r_rx;
    rx_caps_ = message.rx_caps;

    Key128 generated_km{};
    try {
        generate_random(generated_km.data(), generated_km.size());
    } catch (const std::exception& error) {
        return fail(ErrorCode::RandomSourceFailed, error.what());
    }

    Status key_status = accept_km(generated_km);
    secure_zero(generated_km.data(), generated_km.size());
    if (!key_status.ok()) {
        return key_status;
    }

    ByteVector encrypted_km;
    try {
        encrypted_km = km_encryptor(km_, receiver_id_, certificate_);
    } catch (const std::exception& error) {
        return fail(ErrorCode::CryptoCallbackFailed, error.what());
    }
    if (encrypted_km.empty()) {
        return fail(ErrorCode::CryptoCallbackFailed, "KM encryptor returned empty ciphertext");
    }

    outbound.encrypted_km = std::move(encrypted_km);
    state_ = HandshakeState::KmMessageSent;
    return Status::success();
}

Status HandshakeEngine::process_cert_stored(
    const AkeSendCert& message, const StoredKmRecord& record, AkeStoredKm& outbound) {
    if (state_ != HandshakeState::AkeInitSent) {
        return Status::failure(ErrorCode::InvalidState,
                               "AKE_Send_Cert requires AKE_InitSent state");
    }
    if (record.receiver_id != message.receiver_id) {
        return fail(ErrorCode::InvalidArgument,
                    "stored KM ReceiverID does not match AKE_Send_Cert");
    }

    bool km_is_zero = true;
    for (std::uint8_t byte : record.km) {
        if (byte != 0) {
            km_is_zero = false;
            break;
        }
    }
    if (km_is_zero) {
        return fail(ErrorCode::InvalidArgument, "stored KM is empty");
    }

    Status validation = validate_receiver(message);
    if (!validation.ok()) {
        return validation;
    }

    receiver_id_ = message.receiver_id;
    certificate_ = message.certificate;
    r_rx_ = message.r_rx;
    rx_caps_ = message.rx_caps;

    Status key_status = accept_km(record.km);
    if (!key_status.ok()) {
        return key_status;
    }

    outbound.e_kh_km = record.e_kh_km;
    outbound.m = record.m;
    state_ = HandshakeState::KmMessageSent;
    return Status::success();
}

Status HandshakeEngine::process_h_prime(const AkeSendHPrime& message) {
    if (state_ != HandshakeState::KmMessageSent) {
        return Status::failure(ErrorCode::InvalidState,
                              "AKE_Send_H_prime requires KmMessageSent state");
    }
    if (!has_kd_) {
        return fail(ErrorCode::InvalidState, "kd has not been derived");
    }

    const Hmac256 expected =
        compute_h_prime(r_tx_, r_rx_, tx_caps_, rx_caps_, kd_);

    if (!constant_time_equal(expected, message.h_prime)) {
        return fail(ErrorCode::HPrimeMismatch, "H' does not bind the exchanged AKE fields");
    }

    state_ = HandshakeState::AkeComplete;
    return Status::success();
}

Status HandshakeEngine::start_lc(LcInit& outbound) {
    if (state_ != HandshakeState::AkeComplete) {
        return Status::failure(ErrorCode::InvalidState, "LC_Init requires AKE complete state");
    }
    if (circuit_breaker_->open()) {
        return Status::failure(ErrorCode::CircuitOpen, "LC failure circuit is open");
    }

    Random64 r_n_bytes{};
    try {
        generate_random(r_n_bytes.data(), r_n_bytes.size());
    } catch (const std::exception& error) {
        return fail(ErrorCode::RandomSourceFailed, error.what());
    }

    r_n_ = random64_to_u64(r_n_bytes);
    lc_start_millis_ = current_time_millis();
    outbound.r_n = r_n_;
    state_ = HandshakeState::LcInitSent;
    return Status::success();
}

Status HandshakeEngine::process_l_prime(const LcSendLPrime& message, std::int64_t now_millis) {
    if (state_ != HandshakeState::LcInitSent) {
        return Status::failure(ErrorCode::InvalidState,
                               "LC_Send_L_prime requires LcInitSent state");
    }

    const std::int64_t current = now_millis < 0 ? current_time_millis() : now_millis;
    const std::int64_t elapsed = current - lc_start_millis_;
    if (elapsed < 0 || elapsed > kLcWindowMilliseconds) {
        return register_lc_failure(ErrorCode::LcTimeout,
                                   "LC_Send_L_prime exceeded the 20 ms locality window");
    }

    if (!has_kd_) {
        return register_lc_failure(ErrorCode::InvalidState, "kd is unavailable for LC");
    }

    const Random64 r_n_bytes = random64_from_u64(r_n_);
    const Hmac256 expected = compute_l_prime(kd_, r_n_bytes);
    if (!constant_time_equal(expected, message.l_prime)) {
        return register_lc_failure(ErrorCode::LPrimeMismatch, "L' mismatch");
    }

    state_ = HandshakeState::LcVerified;
    return Status::success();
}

Status HandshakeEngine::build_ske(SkeSendEks& outbound) {
    if (state_ != HandshakeState::LcVerified) {
        return Status::failure(ErrorCode::InvalidState,
                               "SKE requires verified LC state");
    }
    if (!has_km_) {
        return fail(ErrorCode::InvalidState, "km is unavailable for SKE derivation");
    }

    Key128 ks{};
    Random64 r_iv_bytes{};
    try {
        generate_random(ks.data(), ks.size());
        generate_random(r_iv_bytes.data(), r_iv_bytes.size());
    } catch (const std::exception& error) {
        return fail(ErrorCode::RandomSourceFailed, error.what());
    }

    const Random64 r_tx_bytes = random64_from_u64(r_tx_);
    const Random64 r_rx_bytes = random64_from_u64(r_rx_);
    const Random64 r_n_bytes = random64_from_u64(r_n_);
    Key128 dkey2 = derive_dkey2(km_, r_tx_bytes, r_rx_bytes, r_n_bytes);
    const Key128 e_ks = encrypt_session_key(dkey2, r_rx_bytes, ks);

    outbound.e_ks = e_ks;
    outbound.r_iv = random64_to_u64(r_iv_bytes);

    ks_ = ks;
    r_iv_ = outbound.r_iv;
    session_keys_available_ = true;

    secure_zero(ks.data(), ks.size());
    secure_zero(r_iv_bytes.data(), r_iv_bytes.size());
    secure_zero(dkey2.data(), dkey2.size());

    wipe_ake_material();
    state_ = HandshakeState::SkeSent;
    return Status::success();
}

Status HandshakeEngine::complete_authentication() {
    if (state_ != HandshakeState::SkeSent) {
        return Status::failure(ErrorCode::InvalidState,
                               "authentication can only complete after SKE_Send_Eks");
    }
    state_ = HandshakeState::Authenticated;
    return Status::success();
}

Status HandshakeEngine::export_session_keys(SessionKeys& keys) const {
    if (state_ != HandshakeState::Authenticated || !session_keys_available_) {
        return Status::failure(ErrorCode::MissingSessionKeys,
                               "ks/r_iv are available only after AKE, LC and SKE complete");
    }
    keys.ks = ks_;
    keys.r_iv = r_iv_;
    return Status::success();
}

Status HandshakeEngine::process_raw_cert_no_stored(
    const ByteVector& raw, const KmEncryptor& km_encryptor, AkeNoStoredKm& outbound) {
    AkeSendCert message;
    try {
        message = AkeSendCert::decode(raw);
    } catch (const ProtocolError& error) {
        return Status::failure(ErrorCode::MalformedMessage, error.what());
    }
    return process_cert_no_stored(message, km_encryptor, outbound);
}

Status HandshakeEngine::process_raw_h_prime(const ByteVector& raw) {
    AkeSendHPrime message;
    try {
        message = AkeSendHPrime::decode(raw);
    } catch (const ProtocolError& error) {
        return Status::failure(ErrorCode::MalformedMessage, error.what());
    }
    return process_h_prime(message);
}

Status HandshakeEngine::process_raw_l_prime(const ByteVector& raw, std::int64_t now_millis) {
    LcSendLPrime message;
    try {
        message = LcSendLPrime::decode(raw);
    } catch (const ProtocolError& error) {
        return Status::failure(ErrorCode::MalformedMessage, error.what());
    }
    return process_l_prime(message, now_millis);
}

void HandshakeEngine::generate_random(std::uint8_t* output, std::size_t length) {
    random_source_(output, length);
}

std::int64_t HandshakeEngine::current_time_millis() const {
    return injected_clock_->now_millis();
}

Status HandshakeEngine::validate_receiver(const AkeSendCert& message) {
    if (!certificate_verifier_) {
        return fail(ErrorCode::CertificateVerificationFailed,
                    "asymmetric certificate verifier callback is missing");
    }

    bool certificate_valid = false;
    try {
        certificate_valid = certificate_verifier_(message.receiver_id, message.certificate);
    } catch (const std::exception& error) {
        return fail(ErrorCode::CertificateVerificationFailed, error.what());
    }
    if (!certificate_valid) {
        return fail(ErrorCode::CertificateVerificationFailed,
                    "receiver certificate signature verification failed");
    }

    if (srm_store_.is_revoked(message.receiver_id)) {
        return fail(ErrorCode::RevokedReceiver, "ReceiverID is present in the SRM revocation table");
    }
    return Status::success();
}

Status HandshakeEngine::accept_km(const Key128& km) {
    km_ = km;
    has_km_ = true;

    const Random64 r_tx_bytes = random64_from_u64(r_tx_);
    const Random64 r_rx_bytes = random64_from_u64(r_rx_);
    const KdMaterial material = derive_kd(km_, r_tx_bytes, r_rx_bytes);
    kd_ = material.kd;
    has_kd_ = true;
    return Status::success();
}

Status HandshakeEngine::register_lc_failure(ErrorCode code, std::string message) {
    const bool circuit_opened = circuit_breaker_->record_failure();
    const ErrorCode reported = circuit_opened ? ErrorCode::CircuitOpen : code;
    message += " (LC failures=" + std::to_string(circuit_breaker_->failure_count()) + ")";
    return fail(reported, std::move(message));
}

void HandshakeEngine::wipe_all_secrets() {
    secure_zero(km_.data(), km_.size());
    has_km_ = false;
    secure_zero(kd_.data(), kd_.size());
    has_kd_ = false;
    secure_zero(ks_.data(), ks_.size());
    session_keys_available_ = false;
    r_iv_ = 0;
    r_n_ = 0;
}

void HandshakeEngine::wipe_ake_material() {
    secure_zero(km_.data(), km_.size());
    has_km_ = false;
    secure_zero(kd_.data(), kd_.size());
    has_kd_ = false;
}

}  // namespace hdcp23
