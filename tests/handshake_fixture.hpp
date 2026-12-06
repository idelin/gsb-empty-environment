#pragma once

#include <algorithm>
#include <cstring>

#include "hdcp23/hmac.hpp"
#include "hdcp23/handshake.hpp"

namespace hdcp23_test {

inline hdcp23::ReceiverId good_receiver_id() {
    return hdcp23::receiver_id_from_u64(0x4844435031ULL);  // "HDCP1"
}

inline hdcp23::ReceiverId revoked_receiver_id() {
    return hdcp23::receiver_id_from_u64(0x5245564f4bULL);  // "REVOK"
}

inline hdcp23::RandomSource deterministic_random_source() {
    return [state = std::uint64_t{0x9e3779b97f4a7c15ULL}](std::uint8_t* output,
                                                           std::size_t length) mutable {
        for (std::size_t i = 0; i < length; ++i) {
            state = state * 6364136223846793005ULL + 1442695040888963407ULL;
            output[i] = static_cast<std::uint8_t>(state >> 56);
        }
    };
}

struct FakeDcpAdapter {
    hdcp23::ByteVector dcp_key{'D', 'C', 'P', '-', 'T', 'E', 'S', 'T', '-', 'K', 'E', 'Y'};

    hdcp23::DeviceCertificate make_certificate(const hdcp23::ReceiverId& id,
                                               const hdcp23::ByteVector& public_material) const {
        hdcp23::ByteWriter writer;
        writer.write_fixed(id);
        writer.write_bytes(public_material);
        hdcp23::DeviceCertificate certificate;
        certificate.tbs = writer.take();
        certificate.signature = sign_body(certificate.tbs);
        return certificate;
    }

    hdcp23::ByteVector sign_body(const hdcp23::ByteVector& body) const {
        const hdcp23::HmacSha256Digest mac = hdcp23::hmac_sha256(dcp_key, body);
        return hdcp23::ByteVector(mac.begin(), mac.end());
    }

    bool verify_certificate(const hdcp23::ReceiverId& id,
                             const hdcp23::DeviceCertificate& certificate) const {
        if (certificate.tbs.size() < hdcp23::kReceiverIdLength) {
            return false;
        }
        hdcp23::ReceiverId signed_id{};
        std::copy(certificate.tbs.begin(), certificate.tbs.begin() + hdcp23::kReceiverIdLength,
                  signed_id.begin());
        if (signed_id != id) {
            return false;
        }
        const hdcp23::HmacSha256Digest expected = hdcp23::hmac_sha256(dcp_key, certificate.tbs);
        if (certificate.signature.size() != expected.size()) {
            return false;
        }
        return hdcp23::constant_time_equal(expected.data(), certificate.signature.data(),
                                           expected.size());
    }

    bool verify_srm(const hdcp23::ByteVector& signed_body,
                   const hdcp23::ByteVector& signature) const {
        const hdcp23::HmacSha256Digest expected = hdcp23::hmac_sha256(dcp_key, signed_body);
        if (signature.size() != expected.size()) {
            return false;
        }
        return hdcp23::constant_time_equal(expected.data(), signature.data(), expected.size());
    }

    hdcp23::ByteVector wrap_km(const hdcp23::Key128& km) const {
        hdcp23::ByteVector wrapped{'T', 'S', 'R', '1'};
        wrapped.insert(wrapped.end(), km.begin(), km.end());
        return wrapped;
    }

    hdcp23::Key128 unwrap_km(const hdcp23::ByteVector& wrapped) const {
        if (wrapped.size() != 20 || wrapped[0] != 'T' || wrapped[1] != 'S' ||
            wrapped[2] != 'R' || wrapped[3] != '1') {
            throw std::runtime_error("invalid fake wrapped KM");
        }
        hdcp23::Key128 km{};
        std::copy(wrapped.begin() + 4, wrapped.end(), km.begin());
        return km;
    }

    hdcp23::SrmMessage make_srm(std::uint16_t version,
                               std::vector<hdcp23::SrmVrl> vrls) const {
        hdcp23::SrmMessage message;
        message.version = version;
        message.vrls = std::move(vrls);
        message.signature = sign_body(message.signed_body());
        return message;
    }
};

struct HandshakeHarness {
    hdcp23::MockClock clock{1000};
    FakeDcpAdapter adapter;
    hdcp23::SrmStore store;
    hdcp23::HandshakeEngine engine;

    hdcp23::AkeInit init;
    hdcp23::AkeSendCert cert;
    hdcp23::AkeNoStoredKm km_message;
    hdcp23::Key128 km{};
    hdcp23::KdMaterial kd_material{};
    hdcp23::LcInit lc_init;
    hdcp23::Random64 r_n{};
    hdcp23::SkeSendEks ske;
    hdcp23::SessionKeys session_keys{};

    hdcp23::Capabilities receiver_caps{0x02, 0x00, 0x01};
    std::uint64_t receiver_random = 0x0123456789abcdefULL;

    HandshakeHarness()
        : store([this](const hdcp23::ByteVector& body, const hdcp23::ByteVector& signature) {
              return adapter.verify_srm(body, signature);
          }),
          engine([this](const hdcp23::ReceiverId& id,
                        const hdcp23::DeviceCertificate& certificate) {
                     return adapter.verify_certificate(id, certificate);
                 },
                 store, &clock, deterministic_random_source()) {}

    void start_ake() { CHECK_STATUS(engine.start_ake(init)); }

    hdcp23::KmEncryptor km_encryptor() {
        return [this](const hdcp23::Key128& km, const hdcp23::ReceiverId&,
                      const hdcp23::DeviceCertificate&) { return adapter.wrap_km(km); };
    }

    void send_cert(const hdcp23::ReceiverId& id = good_receiver_id(),
                   const hdcp23::Capabilities& caps = {},
                   std::uint64_t r_rx = 0) {
        cert = hdcp23::AkeSendCert{};
        cert.receiver_id = id;
        cert.certificate = adapter.make_certificate(id, hdcp23::ByteVector{0x01, 0x02, 0x03, 0x04});
        cert.r_rx = r_rx == 0 ? receiver_random : r_rx;
        cert.rx_caps = caps == hdcp23::Capabilities{} ? receiver_caps : caps;
        CHECK_STATUS(engine.process_cert_no_stored(cert, km_encryptor(), km_message));
        km = adapter.unwrap_km(km_message.encrypted_km);
        kd_material = hdcp23::derive_kd(km, hdcp23::random64_from_u64(init.r_tx),
                                       hdcp23::random64_from_u64(cert.r_rx));
    }

    hdcp23::Hmac256 expected_h_prime(const hdcp23::Capabilities& caps) const {
        return hdcp23::compute_h_prime(init.r_tx, cert.r_rx, init.tx_caps, caps,
                                       kd_material.kd);
    }

    void send_h(const hdcp23::Capabilities& receiver_seen_caps) {
        hdcp23::AkeSendHPrime message;
        message.h_prime = expected_h_prime(receiver_seen_caps);
        CHECK_STATUS(engine.process_h_prime(message));
    }

    void send_h_using_stored_caps() { send_h(cert.rx_caps); }

    void start_lc(std::int64_t now_millis = 1000) {
        clock.set(now_millis);
        CHECK_STATUS(engine.start_lc(lc_init));
        r_n = hdcp23::random64_from_u64(lc_init.r_n);
    }

    hdcp23::LcSendLPrime make_valid_l_prime() const {
        hdcp23::LcSendLPrime message;
        message.l_prime = hdcp23::compute_l_prime(kd_material.kd, r_n);
        return message;
    }

    void send_valid_l(std::int64_t now_millis) {
        CHECK_STATUS(engine.process_l_prime(make_valid_l_prime(), now_millis));
    }

    void send_ske_and_complete() {
        CHECK_STATUS(engine.build_ske(ske));
        CHECK_STATUS(engine.complete_authentication());
        CHECK_STATUS(engine.export_session_keys(session_keys));
    }

    hdcp23::Key128 peer_decrypt_ks() const {
        const hdcp23::Random64 r_tx = hdcp23::random64_from_u64(init.r_tx);
        const hdcp23::Random64 r_rx = hdcp23::random64_from_u64(cert.r_rx);
        const hdcp23::Key128 dkey2 = hdcp23::derive_dkey2(km, r_tx, r_rx, r_n);
        return hdcp23::decrypt_session_key(dkey2, r_rx, ske.e_ks);
    }

    void run_happy_path(std::int64_t lc_now = 1005) {
        start_ake();
        send_cert();
        send_h_using_stored_caps();
        start_lc(1000);
        send_valid_l(lc_now);
        send_ske_and_complete();
    }
};

}  // namespace hdcp23_test
