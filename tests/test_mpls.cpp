#include "mpgre/mpgre.hpp"

#include "packet_builder.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace mpgre_test;

MPGRE_TEST(mpls_missing_bottom_of_stack_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.includeInner = false;
    spec.labels = {LabelSpec{3001U, 0U, 64U, false},
                   LabelSpec{3002U, 0U, 64U, false},
                   LabelSpec{3003U, 0U, 64U, false}};

    std::vector<std::uint8_t> packet = buildPacket(spec);
    mpgre::VerificationResult result = verifier.verify(packet);
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::MplsStackMissingBottom);
    MPGRE_CHECK_EQ(result.packet.labels.size(), 3U);
}

MPGRE_TEST(mpls_truncated_label_word_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    // No GRE checksum and no inner packet: the 12-byte GRE header stays
    // intact while cutting 2 tail bytes leaves only 2 bytes of the label word,
    // so the MPLS bounds check fires.
    PacketSpec spec = goldenSpec();
    spec.gre.cPresent = false;
    spec.includeInner = false;
    spec.labels = {LabelSpec{1001U, 0U, 64U, true}};
    spec.cutTailBytes = 2U;

    std::vector<std::uint8_t> packet = buildPacket(spec);
    mpgre::VerificationResult result = verifier.verify(packet);
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::MplsTruncated);
}

MPGRE_TEST(mpls_stack_beyond_max_depth_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority); // default max depth 8

    PacketSpec spec = goldenSpec();
    spec.includeInner = false;
    spec.labels.clear();
    for (std::uint32_t i = 0; i < 8U; ++i) {
        spec.labels.push_back(LabelSpec{3100U + i, 0U, 64U, false});
    }

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::MplsStackTooDeep);
}

MPGRE_TEST(mpls_nine_label_stack_rejected_even_with_bottom) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.labels.clear();
    for (std::uint32_t i = 0; i < 8U; ++i) {
        spec.labels.push_back(LabelSpec{3200U + i, 0U, 64U, false});
    }
    spec.labels.push_back(LabelSpec{1001U, 0U, 64U, true}); // 9th, bottom

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::MplsStackTooDeep);
}

MPGRE_TEST(mpls_eight_label_stack_with_bottom_accepted) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.labels.clear();
    for (std::uint32_t i = 0; i < 7U; ++i) {
        spec.labels.push_back(LabelSpec{3300U + i, 0U, 64U, false});
    }
    spec.labels.push_back(LabelSpec{1001U, 0U, 64U, true}); // 8th = bottom VPN

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::Ok);
    MPGRE_CHECK_EQ(result.packet.labels.size(), 8U);
}

MPGRE_TEST(mpls_configurable_depth_limit_enforced) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Policy policy;
    policy.maxLabelDepth = 4U;
    mpgre::Verifier verifier(authority, policy);

    PacketSpec spec = goldenSpec();
    spec.labels = {LabelSpec{3401U, 0U, 64U, false},
                  LabelSpec{3402U, 0U, 64U, false},
                  LabelSpec{3403U, 0U, 64U, false},
                  LabelSpec{3404U, 0U, 64U, false},
                  LabelSpec{1001U, 0U, 64U, true}};

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::MplsStackTooDeep);
}

MPGRE_TEST(mpls_ttl_zero_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.labels = {LabelSpec{1001U, 0U, 0U, true}};

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::MplsTtlZero);
}

MPGRE_TEST(mpls_router_alert_label_one_rejected) {
    mpgre::Authority authority = goldenAuthority(); // tunnel peer untrusted
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.labels = {LabelSpec{1U, 0U, 64U, true}}; // Router Alert -> CPU DoS

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::MplsReservedLabel);
    MPGRE_CHECK(result.message.find("1") != std::string::npos);
}

MPGRE_TEST(mpls_gach_label_thirteen_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.labels = {LabelSpec{13U, 0U, 64U, true}}; // Generic Associated Channel

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::MplsReservedLabel);
}

MPGRE_TEST(mpls_reserved_label_buried_as_outer_rejected) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.labels = {LabelSpec{5U, 0U, 64U, false},
                   LabelSpec{1001U, 0U, 64U, true}};

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::MplsReservedLabel);
}

MPGRE_TEST(mpls_cross_vrf_vpn_label_blocked) {
    mpgre::Authority authority = goldenAuthority(); // VRF 100 owns 1001
    MPGRE_CHECK(authority.addTenant(200U, "tenant-b"));
    MPGRE_CHECK(authority.addVpnLabel(200U, 2002U));
    MPGRE_CHECK(authority.addSourcePrefixV4(200U, "172.16.0.0/12"));
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.labels = {LabelSpec{2002U, 0U, 64U, true}}; // tenant-b label injected
    spec.inner.sourceV4 = ipv4(172, 16, 0, 1);

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::MplsLabelCrossVrf);
}

MPGRE_TEST(mpls_bottom_label_not_allocated_blocked) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec spec = goldenSpec();
    spec.labels = {LabelSpec{9999U, 0U, 64U, true}}; // not in any tenant table

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::MplsLabelNotAuthorized);
}

MPGRE_TEST(mpls_spoofed_outer_source_or_key_blocked) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    // Same key as the authorized tunnel but a forged outer source IP.
    PacketSpec spoofedSource = goldenSpec();
    spoofedSource.outer.source = ipv4(203, 0, 113, 9);
    MPGRE_CHECK_ERROR(verifier.verify(buildPacket(spoofedSource)),
                      mpgre::VerifyError::TunnelNotAuthorized);

    // Correct source but an unknown GRE key (another tenant's tunnel).
    PacketSpec wrongKey = goldenSpec();
    wrongKey.gre.key = 0xDEADBEEFU;
    MPGRE_CHECK_ERROR(verifier.verify(buildPacket(wrongKey)),
                      mpgre::VerifyError::TunnelNotAuthorized);
}

MPGRE_TEST(mpls_trusted_peer_policy_can_allow_reserved_label) {
    mpgre::Authority authority;
    MPGRE_CHECK(authority.addTenant(100U, "tenant-a"));
    MPGRE_CHECK(authority.addSourcePrefixV4(100U, "10.0.0.0/24"));
    MPGRE_CHECK(authority.addTunnel(ipv4(198, 51, 100, 1), 0x11223344U, 100U,
                                    true /* trusted */));

    mpgre::Policy policy;
    policy.rejectReservedLabelsForTrusted = false;
    mpgre::Verifier verifier(authority, policy);

    PacketSpec spec = goldenSpec();
    spec.labels = {LabelSpec{1U, 0U, 64U, true}}; // allowed only because trusted

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::Ok);
}
