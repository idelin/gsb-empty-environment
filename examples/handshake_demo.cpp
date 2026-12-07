// Host-facing usage example: two Smart Energy meters complete a CBKE
// handshake over in-process message bytes. Real hosts would transport the
// returned payloads over their Zigbee/APL link and feed peer bytes back.

#include "cbke/cbke.hpp"

#include <cstdio>

using namespace cbke;

namespace {

p256::Scalar random_valid_scalar() {
    for (;;) {
        Bytes raw = random_bytes(32);
        p256::Scalar scalar = p256::scalar_from_bytes(raw);
        if (p256::scalar_is_valid(scalar)) {
            return scalar;
        }
    }
}

} // namespace

int main() {
    const Eui64 ca_eui = eui64_from_hex("cafe000000000001");
    const Eui64 meter_a_eui = eui64_from_hex("0011223344556677");
    const Eui64 meter_b_eui = eui64_from_hex("8899aabbccddeeff");

    p256::Scalar ca_private = random_valid_scalar();
    p256::AffinePoint ca_public =
        p256::scalar_mul(p256::generator(), ca_private.be.data());

    ecqv::TrustStore trust;
    if (trust.add_anchor(ca_eui, ca_public) != Error::Ok) {
        std::printf("failed to install CA anchor\n");
        return 1;
    }
    ecqv::RevocationList revocation;

    std::vector<ecqv::Extension> extensions = {
        {ecqv::EXT_CBKE_SUITE, hex_decode("0002")},
        {ecqv::EXT_PROFILE_ATTRIBUTES, Bytes(10, 0x5a)},
    };

    ecqv::IssuedCertificate cert_a = ecqv::issue_certificate(
        ca_eui, ca_private, meter_a_eui, hex_decode("0102030405060708"),
        random_valid_scalar(), extensions);
    ecqv::IssuedCertificate cert_b = ecqv::issue_certificate(
        ca_eui, ca_private, meter_b_eui, hex_decode("1112131415161718"),
        random_valid_scalar(), extensions);

    EndpointConfig config_a;
    config_a.role = Role::Initiator;
    config_a.static_private = cert_a.subject_private;
    config_a.own_certificate = cert_a.wire;
    config_a.trust = &trust;
    config_a.revocation = &revocation;

    EndpointConfig config_b;
    config_b.role = Role::Responder;
    config_b.static_private = cert_b.subject_private;
    config_b.own_certificate = cert_b.wire;
    config_b.trust = &trust;
    config_b.revocation = &revocation;

    HandshakeConfig handshake{config_a, config_b, random_valid_scalar(),
                              random_valid_scalar()};
    Result<HandshakeOutcome> outcome = run_handshake(handshake);
    if (!outcome.ok()) {
        std::printf("CBKE handshake rejected: %s\n",
                    error_string(outcome.error()));
        return 1;
    }

    const HandshakeOutcome& result = outcome.value();
    std::printf("CBKE handshake completed for %s <-> %s\n",
                eui64_to_hex(meter_a_eui).c_str(),
                eui64_to_hex(meter_b_eui).c_str());
    std::printf("messages: initiate=%zu ephemeral=%zu confirmU=%zu confirmV=%zu bytes\n",
                result.initiate_wire.size(), result.ephemeral_wire.size(),
                result.confirm_u_wire.size(), result.confirm_v_wire.size());
    std::printf("MacKey  = %s\n",
                hex_encode(result.initiator_keys.mac_key).c_str());
    std::printf("KeyData = %s\n",
                hex_encode(result.initiator_keys.key_data).c_str());
    std::printf("keys match on both endpoints: %s\n",
                result.initiator_keys.key_data == result.responder_keys.key_data &&
                        result.initiator_keys.mac_key ==
                            result.responder_keys.mac_key
                    ? "yes"
                    : "no");
    return 0;
}
