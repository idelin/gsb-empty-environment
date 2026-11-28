#include "pgp/keyring.hpp"

#include "test_util.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace {

const pgp::Bytes kKeyBody = test::bytes(
    {4U, 1U, 2U, 3U, 4U, 1U, 0U, 16U, 0xC0U, 0x01U,
     0U, 17U, 0x01U, 0x00U, 0x01U});

const std::array<std::uint8_t, 20> kKeyFingerprint{
    0x6E, 0xEE, 0xD0, 0x08, 0x0F, 0x07, 0xDD, 0x7A, 0x5A, 0x81,
    0x96, 0xBE, 0xE4, 0x49, 0x2A, 0x7E, 0x5C, 0x88, 0xBC, 0xB0};

pgp::Bytes subpacket(std::uint8_t type, const pgp::Bytes& data) {
    pgp::Bytes output;
    const std::size_t length = 1U + data.size();
    output.push_back(static_cast<std::uint8_t>(length));
    output.push_back(type);
    test::append(output, data);
    return output;
}

pgp::Bytes issuer_fingerprint(const std::array<std::uint8_t, 20>& fingerprint) {
    pgp::Bytes data;
    data.push_back(4U);
    data.insert(data.end(), fingerprint.begin(), fingerprint.end());
    return subpacket(33U, data);
}

pgp::Bytes signature_packet(std::uint8_t type, const pgp::Bytes& hashed,
                            const pgp::Bytes& unhashed,
                            std::uint8_t hash_algorithm = 8U) {
    pgp::Bytes body = test::bytes({4U, type, 1U, hash_algorithm});
    test::append_u16(body, static_cast<std::uint16_t>(hashed.size()));
    test::append(body, hashed);
    test::append_u16(body, static_cast<std::uint16_t>(unhashed.size()));
    test::append(body, unhashed);
    test::append(body, test::bytes({0U, 0U}));
    test::append(body, test::bytes({0U, 16U, 0x80U, 0x00U}));
    return test::new_packet(2U, body);
}

pgp::Bytes reverse_binding_signature(
    const std::array<std::uint8_t, 20>& subkey_fingerprint) {
    pgp::Bytes hashed;
    test::append(hashed, issuer_fingerprint(subkey_fingerprint));
    return signature_packet(0x19U, hashed, {});
}

pgp::Bytes binding_signature(
    const std::array<std::uint8_t, 20>& primary_fingerprint,
    const std::array<std::uint8_t, 20>& subkey_fingerprint,
    bool include_reverse, bool put_key_flags_in_unhashed) {
    pgp::Bytes hashed;
    test::append(hashed, issuer_fingerprint(primary_fingerprint));
    pgp::Bytes unhashed;
    const pgp::Bytes key_flags = subpacket(27U, test::bytes({0x02U}));
    if (put_key_flags_in_unhashed) {
        test::append(unhashed, key_flags);
    } else {
        test::append(hashed, key_flags);
    }
    if (include_reverse) {
        const pgp::Bytes reverse =
            reverse_binding_signature(subkey_fingerprint);
        pgp::Bytes reverse_body(reverse.begin() + 2, reverse.end());
        if (reverse_body.size() >= 192U) {
            return {};
        }
        test::append(hashed, subpacket(32U, reverse_body));
    }
    return signature_packet(0x18U, hashed, unhashed);
}

pgp::Bytes keyring_stream(bool include_reverse,
                          bool put_key_flags_in_unhashed) {
    pgp::Bytes output = test::new_packet(6U, kKeyBody);
    test::append(output, test::new_packet(14U, kKeyBody));
    test::append(output,
                 binding_signature(kKeyFingerprint, kKeyFingerprint,
                                   include_reverse,
                                   put_key_flags_in_unhashed));
    return output;
}

}  // namespace

int main() {
    {
        const pgp::Bytes input = test::new_packet(6U, kKeyBody);
        const auto result =
            pgp::parse_packet_stream(pgp::ByteView(input));
        CHECK_TRUE(result.ok());
        CHECK_TRUE(result.packets.size() == 1U);
        pgp::PublicKeyInfo key;
        pgp::Error error;
        CHECK_TRUE(pgp::parse_public_key_packet(result.packets[0], key,
                                                &error));
        CHECK_TRUE(key.fingerprint == kKeyFingerprint);
        CHECK_TRUE(key.fingerprint_hex() ==
                   "6eeed0080f07dd7a5a8196bee4492a7e5c88bcb0");
    }
    {
        const auto report = pgp::parse_keyring(pgp::ByteView(
            keyring_stream(true, false)));
        CHECK_TRUE(report.ok());
        CHECK_TRUE(report.keys.size() == 1U);
        CHECK_TRUE(report.keys[0].subkeys.size() == 1U);
        CHECK_TRUE(report.keys[0].subkeys[0].signing_capable);
        CHECK_TRUE(report.keys[0].subkeys[0].has_primary_key_binding);
    }
    {
        const auto report = pgp::parse_keyring(pgp::ByteView(
            keyring_stream(false, false)));
        CHECK_TRUE(report.contains(
            pgp::ErrorCode::MissingPrimaryKeyBindingSignature));
    }
    {
        const auto report = pgp::parse_keyring(pgp::ByteView(
            keyring_stream(true, true)));
        CHECK_TRUE(report.contains(
            pgp::ErrorCode::UnhashedCriticalSubpacket));
    }
    {
        const auto report = pgp::parse_keyring(pgp::ByteView(
            keyring_stream(false, false)),
            pgp::PacketLimits{},
            pgp::KeyringOptions{false, 8U});
        CHECK_FALSE(report.contains(
            pgp::ErrorCode::MissingPrimaryKeyBindingSignature));
    }
    {
        pgp::Bytes output = test::new_packet(14U, kKeyBody);
        const auto report =
            pgp::parse_keyring(pgp::ByteView(output));
        CHECK_TRUE(report.contains(pgp::ErrorCode::OrphanSubkey));
    }
    {
        pgp::Bytes hashed;
        test::append(hashed, issuer_fingerprint(kKeyFingerprint));
        test::append(hashed, subpacket(27U, test::bytes({0x02U})));
        pgp::Bytes unhashed =
            subpacket(9U, test::bytes({0U, 0U, 0U, 10U}));
        pgp::Bytes output = test::new_packet(6U, kKeyBody);
        test::append(output, test::new_packet(14U, kKeyBody));
        test::append(output,
                     signature_packet(0x18U, hashed, unhashed));
        const auto report = pgp::parse_keyring(pgp::ByteView(output));
        CHECK_TRUE(report.contains(
            pgp::ErrorCode::UnhashedCriticalSubpacket));
    }
    {
        pgp::Bytes output = test::new_packet(6U, kKeyBody);
        test::append(output,
                     signature_packet(0x13U, {}, {}, 1U));
        const auto report = pgp::parse_keyring(pgp::ByteView(output));
        CHECK_TRUE(report.contains(pgp::ErrorCode::WEAK_HASH_ALGORITHM));
    }

    return test::finish();
}
