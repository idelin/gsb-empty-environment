#include "mpgre/mpgre.hpp"

#include "packet_builder.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace mpgre_test;

MPGRE_TEST(gre_compliant_mpls_over_gre_verified) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    std::vector<std::uint8_t> packet = buildPacket(goldenSpec());
    mpgre::VerificationResult result = verifier.verify(packet);

    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::Ok);
    MPGRE_CHECK_EQ(result.packet.outerSourceIp, ipv4(198, 51, 100, 1));
    MPGRE_CHECK_EQ(result.packet.outerProtocol, mpgre::kIpProtoGre);
    MPGRE_CHECK(result.packet.greC);
    MPGRE_CHECK(result.packet.greK);
    MPGRE_CHECK(result.packet.greS);
    MPGRE_CHECK_EQ(result.packet.greProtocol, 0x8847U);
    MPGRE_CHECK_EQ(result.packet.greHeaderLength, 16U); // 4 base + 4 C-word + 4 K + 4 S
    MPGRE_CHECK_EQ(result.packet.greKey, 0x11223344U);
    MPGRE_CHECK_EQ(result.packet.greSequence, 1U);
    MPGRE_CHECK_EQ(result.packet.labels.size(), 2U);
    MPGRE_CHECK_EQ(result.packet.labels[0].label, 20001U);
    MPGRE_CHECK(!result.packet.labels[0].bottom);
    MPGRE_CHECK_EQ(result.packet.labels[0].ttl, 64U);
    MPGRE_CHECK_EQ(result.packet.labels[1].label, 1001U);
    MPGRE_CHECK(result.packet.labels[1].bottom);
    MPGRE_CHECK_EQ(result.packet.bottomVpnLabel, 1001U);
    MPGRE_CHECK_EQ(result.packet.matchedVrf, 100U);
    MPGRE_CHECK_EQ(result.packet.innerVersion, 4U);
    MPGRE_CHECK_EQ(result.packet.innerSourceFamily, 4U);
    MPGRE_CHECK_EQ(result.packet.innerSource[0], 10U);
    MPGRE_CHECK_EQ(result.packet.innerSource[1], 0U);
    MPGRE_CHECK_EQ(result.packet.innerSource[3], 7U);
}

MPGRE_TEST(gre_key_only_tunnel_without_c_and_s_ok) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.gre.cPresent = false;
    spec.gre.sPresent = false;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::Ok);
    MPGRE_CHECK_EQ(result.packet.greHeaderLength, 8U); // 4 base + 4 Key
}

MPGRE_TEST(gre_reserved0_nine_bits_nonzero_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.gre.extraFlags = 0x0100U; // inside Reserved0 mask 0x0FF8

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::GreReservedBitsSet);
}

MPGRE_TEST(gre_legacy_routing_bit_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.gre.extraFlags = mpgre::kGreFlagLegacyRouting;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::GreReservedBitsSet);
}

MPGRE_TEST(gre_version_one_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.gre.version = 1U;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::GreVersionMismatch);
}

MPGRE_TEST(gre_protocol_not_mpls_unicast_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.gre.protocol = 0x0800U; // plain IPv4 carried in GRE

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::GreProtocolUnsupported);
}

MPGRE_TEST(gre_checksum_field_corruption_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.gre.corruptChecksum = true;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::GreChecksumBad);
}

MPGRE_TEST(gre_checksum_covers_entire_payload) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    std::vector<std::uint8_t> packet = buildPacket(goldenSpec());
    // Flip one payload byte after the checksum was computed. The outer IPv4
    // header checksum only covers the 20-byte header and stays valid.
    packet.back() = static_cast<std::uint8_t>(packet.back() ^ 0x01U);

    mpgre::VerificationResult result = verifier.verify(packet);
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::GreChecksumBad);
}

MPGRE_TEST(gre_reserved1_nonzero_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.gre.reserved1 = 0x0001U;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::GreReserved1NonZero);
}

MPGRE_TEST(outer_ip_header_checksum_bad_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.outer.badHeaderChecksum = true;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::OuterIpChecksumBad);
}

MPGRE_TEST(outer_fragmented_packet_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.outer.fragmentFlagsOffset = 0x2000U; // MF bit

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::OuterIpFragmented);
}

MPGRE_TEST(outer_protocol_not_gre_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.outer.protocol = 6U; // TCP

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::OuterProtocolNotGre);
}

MPGRE_TEST(outer_null_and_truncated_buffers_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    mpgre::VerificationResult nullResult = verifier.verify(nullptr, 0U);
    MPGRE_CHECK_ERROR(nullResult, mpgre::VerifyError::NullPacket);

    std::vector<std::uint8_t> tiny(10U, 0x45U);
    mpgre::VerificationResult shortResult = verifier.verify(tiny);
    MPGRE_CHECK_ERROR(shortResult, mpgre::VerifyError::OuterIpTruncated);
}

MPGRE_TEST(outer_total_length_not_closed_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    std::vector<std::uint8_t> packet = buildPacket(goldenSpec());
    mpgre::storeBe16(packet.data() + 2U, 9999U);

    mpgre::VerificationResult result = verifier.verify(packet);
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::OuterIpLengthMismatch);
}

MPGRE_TEST(gre_option_word_truncation_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    std::vector<std::uint8_t> packet = buildPacket(goldenSpec());
    // Keep only the 20-byte outer header plus 6 GRE bytes (flags+proto and
    // half of the C option word). Fix the outer length and its checksum.
    packet.resize(26U);
    mpgre::storeBe16(packet.data() + 2U, static_cast<std::uint16_t>(packet.size()));
    mpgre::storeBe16(packet.data() + 10U, 0U);
    mpgre::storeBe16(packet.data() + 10U,
                     mpgre::internetChecksum(packet.data(), 20U));

    mpgre::VerificationResult result = verifier.verify(packet);
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::GreTruncated);
}
