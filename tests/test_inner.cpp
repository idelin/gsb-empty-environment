#include "mpgre/mpgre.hpp"

#include "packet_builder.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace mpgre_test;

MPGRE_TEST(inner_ipv4_source_prefix_outside_tenant_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.inner.sourceV4 = ipv4(8, 8, 8, 8); // not in 10.0.0.0/24

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::InnerSourcePrefixMismatch);
}

MPGRE_TEST(inner_nested_gre_protocol_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.inner.protocolV4 = mpgre::kIpProtoGre;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::InnerNestedTunnel);
}

MPGRE_TEST(inner_nested_ip_in_ip_protocol_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.inner.protocolV4 = mpgre::kIpProtoIpInIp;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::InnerNestedTunnel);
}

MPGRE_TEST(inner_nested_mpls_in_ip_protocol_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.inner.protocolV4 = mpgre::kIpProtoMplsInIp;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::InnerNestedTunnel);
}

MPGRE_TEST(inner_ipv6_compliant_prefix_accepted) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.inner.version = 6U; // default source 2001:db8::1, inside /64

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::Ok);
    MPGRE_CHECK_EQ(result.packet.innerVersion, 6U);
    MPGRE_CHECK_EQ(result.packet.innerSourceFamily, 6U);
    MPGRE_CHECK_EQ(result.packet.innerSource[0], 0x20U);
    MPGRE_CHECK_EQ(result.packet.innerSource[1], 0x01U);
    MPGRE_CHECK_EQ(result.packet.innerSource[3], 0xB8U);
}

MPGRE_TEST(inner_ipv6_source_prefix_outside_tenant_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.inner.version = 6U;
    spec.inner.sourceV6 = {{0x20U, 0x01U, 0x0DU, 0xB9U, 0, 0, 0, 0,
                             0, 0, 0, 0, 0, 0, 0, 0x01U}}; // 2001:db9::1

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::InnerSourcePrefixMismatch);
}

MPGRE_TEST(inner_ipv6_next_header_gre_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.inner.version = 6U;
    spec.inner.nextHeaderV6 = mpgre::kIpProtoGre;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::InnerNestedTunnel);
}

MPGRE_TEST(inner_ipv6_hopbyhop_extension_accepted) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    // Hop-by-Hop header (type 0), 8 bytes: Next Header = UDP (17),
    // Hdr Ext Len = 0 (one 8-byte unit), six option bytes.
    const std::array<std::uint8_t, 16> source = {
        {0x20U, 0x01U, 0x0DU, 0xB8U, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x07U}};
    const std::array<std::uint8_t, 16> destination = {
        {0x20U, 0x01U, 0x0DU, 0xB8U, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x09U}};
    std::vector<std::uint8_t> chain = {17U, 0U, 0U, 0U, 0U, 0U, 0U, 0U};
    std::vector<std::uint8_t> inner =
        buildIpv6WithExtensions(0U, chain, {0xAAU, 0xBBU}, source, destination);

    PacketSpec spec = goldenSpec();
    spec.rawInner = inner;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::Ok);
}

MPGRE_TEST(inner_ipv6_extension_chain_hiding_gre_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    // Hop-by-Hop extension whose Next Header is GRE (47): a nested tunnel
    // smuggled behind an extension header must be detected.
    const std::array<std::uint8_t, 16> source = {
        {0x20U, 0x01U, 0x0DU, 0xB8U, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x01U}};
    const std::array<std::uint8_t, 16> destination = {
        {0x20U, 0x01U, 0x0DU, 0xB8U, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x02U}};
    std::vector<std::uint8_t> chain = {mpgre::kIpProtoGre, 0U,
                                      0U, 0U, 0U, 0U, 0U, 0U};
    std::vector<std::uint8_t> inner =
        buildIpv6WithExtensions(0U, chain, {0x10U, 0x20U}, source, destination);

    PacketSpec spec = goldenSpec();
    spec.rawInner = inner;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::InnerNestedTunnel);
}

MPGRE_TEST(inner_ipv4_length_closure_mismatch_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.inner.totalLengthOverrideV4 = 999U;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::InnerLengthClosure);
}

MPGRE_TEST(inner_ipv6_length_closure_mismatch_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.inner.version = 6U;
    spec.inner.payloadLengthOverrideV6 = 100U;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::InnerLengthClosure);
}

MPGRE_TEST(inner_bad_version_nibble_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.gre.cPresent = false; // avoid GRE checksum over the mutated byte
    PacketLayout layout;
    std::vector<std::uint8_t> packet = buildPacket(spec, &layout);
    MPGRE_CHECK(layout.innerOffset > 0U);
    packet[layout.innerOffset] = 0x55U; // version nibble 5

    mpgre::VerificationResult result = verifier.verify(packet);
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::InnerVersionMismatch);
}

MPGRE_TEST(inner_ipv4_fragmented_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.inner.fragmentFlagsOffsetV4 = 0x2000U; // MF

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::InnerFragmented);
}
