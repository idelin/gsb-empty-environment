#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "hdcp23/breaker.hpp"
#include "hdcp23/clock.hpp"
#include "hdcp23/kdf.hpp"
#include "hdcp23/messages.hpp"
#include "hdcp23/result.hpp"
#include "hdcp23/srm.hpp"

namespace hdcp23 {

using CertificateVerifier =
    std::function<bool(const ReceiverId& receiver_id, const DeviceCertificate& certificate)>;

using KmEncryptor =
    std::function<ByteVector(const Key128& km, const ReceiverId& receiver_id,
                             const DeviceCertificate& certificate)>;

using RandomSource = std::function<void(std::uint8_t* output, std::size_t length)>;

RandomSource make_default_random_source();

inline constexpr Capabilities kDefaultTxCapabilities{0x02, 0x00, 0x00};

struct StoredKmRecord {
    ReceiverId receiver_id{};
    Key128 km{};
    Key128 e_kh_km{};
    Key128 m{};
};

struct SessionKeys {
    Key128 ks{};
    std::uint64_t r_iv = 0;
};

enum class HandshakeState : std::uint8_t {
    Idle,
    AkeInitSent,
    KmMessageSent,
    AkeComplete,
    LcInitSent,
    LcVerified,
    SkeSent,
    Authenticated,
    Failed
};

enum class HandshakePhase : std::uint8_t {
    Idle,
    Ake,
    Lc,
    Ske,
    Authenticated,
    Failed
};

class HandshakeEngine {
public:
    HandshakeEngine(CertificateVerifier certificate_verifier,
                    SrmStore& srm_store,
                    Clock* clock = nullptr,
                    RandomSource random_source = {},
                    std::shared_ptr<LcCircuitBreaker> circuit_breaker = nullptr);

    ~HandshakeEngine();

    HandshakeEngine(const HandshakeEngine&) = delete;
    HandshakeEngine& operator=(const HandshakeEngine&) = delete;

    HandshakeState state() const noexcept { return state_; }
    HandshakePhase phase() const noexcept;

    LcCircuitBreaker& circuit_breaker() noexcept { return *circuit_breaker_; }
    const LcCircuitBreaker& circuit_breaker() const noexcept { return *circuit_breaker_; }

    // Clears all session secrets and returns to Idle. The cumulative LC
    // breaker is intentionally retained so reset cannot bypass a trip.
    void reset();
    void reset_circuit_breaker();

    Status start_ake(AkeInit& outbound,
                     const Capabilities& tx_caps = kDefaultTxCapabilities);

    Status process_cert_no_stored(const AkeSendCert& message, const KmEncryptor& km_encryptor,
                                 AkeNoStoredKm& outbound);

    Status process_cert_stored(const AkeSendCert& message, const StoredKmRecord& record,
                               AkeStoredKm& outbound);

    Status process_h_prime(const AkeSendHPrime& message);

    Status start_lc(LcInit& outbound);

    // now_millis < 0 uses the injected clock. A supplied timestamp makes the
    // 20 ms deadline deterministic in unit tests.
    Status process_l_prime(const LcSendLPrime& message, std::int64_t now_millis = -1);

    Status build_ske(SkeSendEks& outbound);
    Status complete_authentication();

    Status export_session_keys(SessionKeys& keys) const;

    Status process_raw_cert_no_stored(const ByteVector& raw, const KmEncryptor& km_encryptor,
                                      AkeNoStoredKm& outbound);
    Status process_raw_h_prime(const ByteVector& raw);
    Status process_raw_l_prime(const ByteVector& raw, std::int64_t now_millis = -1);

private:
    Status fail(ErrorCode code, std::string message);
    void wipe_all_secrets();
    void wipe_ake_material();
    void generate_random(std::uint8_t* output, std::size_t length);
    std::int64_t current_time_millis() const;
    Status validate_receiver(const AkeSendCert& message);
    Status accept_km(const Key128& km);
    Status register_lc_failure(ErrorCode code, std::string message);

    CertificateVerifier certificate_verifier_;
    SrmStore& srm_store_;
    Clock* injected_clock_;
    std::unique_ptr<SystemClock> owned_clock_;
    RandomSource random_source_;
    std::shared_ptr<LcCircuitBreaker> circuit_breaker_;

    HandshakeState state_ = HandshakeState::Idle;

    std::uint64_t r_tx_ = 0;
    Capabilities tx_caps_{0x02, 0x00, 0x00};

    ReceiverId receiver_id_{};
    DeviceCertificate certificate_;
    std::uint64_t r_rx_ = 0;
    Capabilities rx_caps_{};

    Key128 km_{};
    bool has_km_ = false;
    Hmac256 kd_{};
    bool has_kd_ = false;

    std::uint64_t r_n_ = 0;
    std::int64_t lc_start_millis_ = 0;

    Key128 ks_{};
    std::uint64_t r_iv_ = 0;
    bool session_keys_available_ = false;
};

}  // namespace hdcp23
