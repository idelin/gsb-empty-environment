#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace eigrpsec;
using namespace eigrpsec_test;

namespace {

AuthVerdict verifyBytes(const std::vector<uint8_t>& packet, const IpAddress& source,
                         KeyChain& chain, uint64_t nowMs = 1000) {
    const ParseResult parsed = parseEigrpPacket(packet);
    if (!parsed.valid) {
        return AuthVerdict{};
    }
    return verifyAuthentication(parsed.packet, source, chain, nowMs);
}

std::vector<uint8_t> signedHelloWithKey(const Key& key, uint32_t keySequence = 1,
                                        const IpAddress& source = srcA(),
                                        uint16_t asn = 100) {
    EigrpHeader header = makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello), 0, 0, 0, asn);
    return signEigrpPacket(header, {makeParametersTlv()}, source, key, keySequence);
}

} // namespace

EIGRP_TEST_CASE(sha256_sign_verify_roundtrip_and_wire_shape) {
    const Key key = makeKey(1, "eigrp-shared-secret");
    const std::vector<uint8_t> packet = signedHelloWithKey(key, 42);

    // Header 20 + Authentication TLV 56 + Parameters TLV 22.
    CHECK_EQ(packet.size(), 20u + 56u + 22u);

    const ParseResult parsed = parseEigrpPacket(packet);
    CHECK(parsed.valid);
    CHECK_EQ(parsed.packet.authenticationTlvIndex, 0u);
    const ParsedTlv& authTlv = parsed.packet.tlvs[0];
    CHECK_EQ(authTlv.type, uint16_t{0x0002});
    CHECK_EQ(authTlv.length, uint16_t{56});

    AuthTlv decoded;
    std::string error;
    CHECK(decodeAuthTlv(authTlv, decoded, error));
    CHECK_EQ(decoded.authType, uint16_t{3});
    CHECK_EQ(decoded.keySize, uint16_t{32});
    CHECK_EQ(decoded.keyId, uint32_t{1});
    CHECK_EQ(decoded.keySequence, uint32_t{42});
    CHECK_EQ(decoded.digest.size(), 32u);
    CHECK(decoded.reserved[0] == 0 && decoded.reserved[7] == 0);

    KeyChain chain;
    chain.addKey(key);
    const AuthVerdict verdict = verifyAuthentication(parsed.packet, srcA(), chain, 1000);
    CHECK(verdict.authenticated);
    CHECK_EQ(verdict.reason, RejectReason::None);
    CHECK_EQ(verdict.keyId, 1u);
    CHECK_EQ(verdict.keySequence, 42u);

    // Signing is deterministic for fixed inputs.
    const std::vector<uint8_t> again = signedHelloWithKey(key, 42);
    CHECK(again == packet);
}

EIGRP_TEST_CASE(tampered_header_tlv_and_digest_fail_hmac) {
    const Key key = makeKey(1, "eigrp-shared-secret");
    KeyChain chain;
    chain.addKey(key);
    const std::vector<uint8_t> original = signedHelloWithKey(key);

    // Tamper header Sequence, then recompute the unkeyed checksum so the
    // failure is attributable to HMAC rather than the checksum layer.
    std::vector<uint8_t> mutated = original;
    mutated[8] ^= 0x01;
    patchEigrpChecksum(mutated);
    CHECK_EQ(verifyBytes(mutated, srcA(), chain).reason, RejectReason::BadDigest);

    // Tamper a K-value byte inside the Parameters TLV.
    const ParseResult originalParsed = parseEigrpPacket(original);
    const ParsedTlv& parameters =
        originalParsed.packet.tlvs[originalParsed.packet.authenticationTlvIndex + 1];
    mutated = original;
    mutated[parameters.offset + 4 + 2] ^= 0xff; // K3
    patchEigrpChecksum(mutated);
    CHECK_EQ(verifyBytes(mutated, srcA(), chain).reason, RejectReason::BadDigest);

    // Tamper a digest byte and recompute checksum.
    const ParsedTlv& authTlv = originalParsed.packet.tlvs[originalParsed.packet.authenticationTlvIndex];
    const std::size_t digestOffset = authDigestAbsoluteOffset(authTlv);
    mutated = original;
    mutated[digestOffset + 5] ^= 0x01;
    patchEigrpChecksum(mutated);
    CHECK_EQ(verifyBytes(mutated, srcA(), chain).reason, RejectReason::BadDigest);

    // Without checksum repair the checksum layer rejects first.
    mutated = original;
    mutated[parameters.offset + 4 + 2] ^= 0xff;
    const ParseResult brokenChecksum = parseEigrpPacket(mutated);
    CHECK(!brokenChecksum.valid);
    CHECK_EQ(brokenChecksum.error.code, ParseErrorCode::BadChecksum);
}

EIGRP_TEST_CASE(source_address_and_as_binding_enforced) {
    const Key key = makeKey(7, "binding-secret");
    KeyChain chain;
    chain.addKey(key);

    const std::vector<uint8_t> v4Packet = signedHelloWithKey(key, 1, srcA(), 100);
    CHECK(verifyBytes(v4Packet, srcA(), chain).authenticated);

    // Same EIGRP payload presented with a spoofed IPv4 source fails binding.
    const AuthVerdict spoofed = verifyBytes(v4Packet, srcB(), chain);
    CHECK(!spoofed.authenticated);
    CHECK_EQ(spoofed.reason, RejectReason::BadDigest);

    // IPv6 source (16-octet binding domain) round trip and mismatch.
    const std::vector<uint8_t> v6Packet = signedHelloWithKey(key, 1, srcV6(), 100);
    CHECK(verifyBytes(v6Packet, srcV6(), chain).authenticated);
    const IpAddress otherV6 =
        IpAddress::ipv6({0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02});
    CHECK_EQ(verifyBytes(v6Packet, otherV6, chain).reason, RejectReason::BadDigest);

    // Mixing an IPv4-bound packet with an IPv6 caller address fails.
    CHECK_EQ(verifyBytes(v4Packet, srcV6(), chain).reason, RejectReason::BadDigest);

    // Changing the AS field (covered by header + AS binding) breaks HMAC.
    std::vector<uint8_t> asChanged = v4Packet;
    writeBe16(asChanged.data() + 18, 200);
    patchEigrpChecksum(asChanged);
    const ParseResult parsed = parseEigrpPacket(asChanged);
    CHECK(parsed.valid);
    const AuthVerdict asVerdict =
        verifyAuthentication(parsed.packet, srcA(), chain, 1000);
    CHECK_EQ(asVerdict.reason, RejectReason::BadDigest);
}

EIGRP_TEST_CASE(missing_authentication_rejected) {
    const std::vector<uint8_t> packet =
        buildUnsignedPacket(makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello)),
                           {makeParametersTlv()});
    KeyChain chain;
    chain.addKey(makeKey(1, "secret"));
    const AuthVerdict verdict = verifyBytes(packet, srcA(), chain);
    CHECK(!verdict.authenticated);
    CHECK_EQ(verdict.reason, RejectReason::MissingAuthentication);
}

EIGRP_TEST_CASE(md5_downgrade_and_unknown_type_blocked) {
    KeyChain chain;
    chain.addKey(makeKey(1, "secret"));

    auto buildTypedAuthPacket = [](uint16_t authType, uint16_t keySize,
                                   const std::vector<uint8_t>& digest) {
        AuthTlv auth;
        auth.authType = authType;
        auth.keySize = keySize;
        auth.keyId = 1;
        auth.keySequence = 0;
        auth.reserved.fill(0);
        auth.digest = digest;
        return buildEigrpPacket(makeHeader(static_cast<uint8_t>(EigrpOpcode::Hello)),
                                {Tlv{kAuthTlvType, auth.encodeValue()}, makeParametersTlv()},
                                true);
    };

    // Legacy MD5 (Auth Type 2) with a syntactically valid 16-octet digest.
    const std::vector<uint8_t> md5Packet =
        buildTypedAuthPacket(kAuthTypeMd5Legacy, kMd5DigestLength, std::vector<uint8_t>(16, 0x11));
    const AuthVerdict md5Verdict = verifyBytes(md5Packet, srcA(), chain);
    CHECK(!md5Verdict.authenticated);
    CHECK_EQ(md5Verdict.reason, RejectReason::AuthDowngradeMd5);

    // Unknown authentication type is rejected rather than accepted.
    const std::vector<uint8_t> weirdPacket =
        buildTypedAuthPacket(99, 32, std::vector<uint8_t>(32, 0x22));
    CHECK_EQ(verifyBytes(weirdPacket, srcA(), chain).reason,
             RejectReason::UnsupportedAuthType);
}

EIGRP_TEST_CASE(unknown_key_window_and_wrong_secret) {
    const Key correct = makeKey(1, "correct-secret", 1000, 2000);
    const std::vector<uint8_t> packet = signedHelloWithKey(correct, 1);

    KeyChain noMatchingId;
    noMatchingId.addKey(makeKey(2, "correct-secret"));
    CHECK_EQ(verifyBytes(packet, srcA(), noMatchingId, 1500).reason,
             RejectReason::UnknownKeyId);

    KeyChain windowed;
    windowed.addKey(correct);
    CHECK_EQ(verifyBytes(packet, srcA(), windowed, 500).reason,
             RejectReason::KeyOutsideValidityWindow);
    CHECK(verifyBytes(packet, srcA(), windowed, 1000).authenticated); // window start
    CHECK(verifyBytes(packet, srcA(), windowed, 1999).authenticated); // inside
    CHECK_EQ(verifyBytes(packet, srcA(), windowed, 2000).reason,
             RejectReason::KeyOutsideValidityWindow); // half-open end

    KeyChain wrongSecret;
    wrongSecret.addKey(makeKey(1, "attacker-secret", 0, std::numeric_limits<int64_t>::max()));
    CHECK_EQ(verifyBytes(packet, srcA(), wrongSecret, 1500).reason, RejectReason::BadDigest);
}

EIGRP_TEST_CASE(multi_key_rotation_time_windows) {
    Key key1 = makeKey(1, "key-one", 0, 1000);
    Key key2 = makeKey(2, "key-two", 500, 5000);
    const std::vector<uint8_t> packetKey1 = signedHelloWithKey(key1, 1, srcA(), 100);
    const std::vector<uint8_t> packetKey2 = signedHelloWithKey(key2, 2, srcA(), 100);

    KeyChain chain;
    chain.addKey(key1);
    chain.addKey(key2);
    CHECK_EQ(chain.size(), 2u);

    // t=200: only key 1 is in its accept window.
    CHECK(verifyBytes(packetKey1, srcA(), chain, 200).authenticated);
    CHECK_EQ(verifyBytes(packetKey2, srcA(), chain, 200).reason,
             RejectReason::KeyOutsideValidityWindow);

    // t=700: overlap window; both keys verify their own packets.
    CHECK(verifyBytes(packetKey1, srcA(), chain, 700).authenticated);
    CHECK(verifyBytes(packetKey2, srcA(), chain, 700).authenticated);

    // t=1200: key 1 expired; key 2 carries the rotation.
    CHECK_EQ(verifyBytes(packetKey1, srcA(), chain, 1200).reason,
             RejectReason::KeyOutsideValidityWindow);
    CHECK(verifyBytes(packetKey2, srcA(), chain, 1200).authenticated);

    // t=4000: key 2 still valid.
    CHECK(verifyBytes(packetKey2, srcA(), chain, 4000).authenticated);

    // A packet signed with key 1's secret but presented with Key ID 2 cannot
    // verify (Key IDs select independent secrets).
    const Key id2WithKey1Secret = makeKey(2, "key-one");
    const std::vector<uint8_t> crossPacket =
        signedHelloWithKey(id2WithKey1Secret, 1);
    CHECK_EQ(verifyBytes(crossPacket, srcA(), chain, 700).reason, RejectReason::BadDigest);
}
