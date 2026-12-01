#include "mpgre/mpgre.hpp"

#include <array>
#include <cstdint>
#include <vector>

#include "packet_builder.hpp"
#include "test_framework.hpp"
#include "test_helpers.hpp"

using namespace mpgre_test;

MPGRE_TEST(prefix_parser_v4_cidr_and_matching) {
    mpgre::Ipv4Prefix prefix;
    MPGRE_CHECK(mpgre::parseIpv4Prefix("10.0.0.0/24", prefix));
    MPGRE_CHECK_EQ(prefix.prefixLength, 24U);
    MPGRE_CHECK(mpgre::ipv4PrefixContains(prefix, ipv4(10, 0, 0, 1)));
    MPGRE_CHECK(mpgre::ipv4PrefixContains(prefix, ipv4(10, 0, 0, 255)));
    MPGRE_CHECK(!mpgre::ipv4PrefixContains(prefix, ipv4(10, 0, 1, 1)));
    MPGRE_CHECK(!mpgre::ipv4PrefixContains(prefix, ipv4(10, 1, 0, 1)));

    mpgre::Ipv4Prefix host;
    MPGRE_CHECK(mpgre::parseIpv4Prefix("192.0.2.1", host));
    MPGRE_CHECK_EQ(host.prefixLength, 32U);
    MPGRE_CHECK(mpgre::ipv4PrefixContains(host, ipv4(192, 0, 2, 1)));
    MPGRE_CHECK(!mpgre::ipv4PrefixContains(host, ipv4(192, 0, 2, 2)));

    mpgre::Ipv4Prefix bad;
    MPGRE_CHECK(!mpgre::parseIpv4Prefix("10.0.0.0/33", bad));
    MPGRE_CHECK(!mpgre::parseIpv4Prefix("10.0.0.256/24", bad));
    MPGRE_CHECK(!mpgre::parseIpv4Prefix("not-an-ip", bad));
}

MPGRE_TEST(prefix_parser_v6_cidr_and_compression) {
    mpgre::Ipv6Prefix prefix;
    MPGRE_CHECK(mpgre::parseIpv6Prefix("2001:db8::/64", prefix));
    MPGRE_CHECK_EQ(prefix.prefixLength, 64U);
    std::array<std::uint8_t, 16> inside{{0x20, 0x01, 0x0D, 0xB8, 0, 0, 0, 0,
                                         0, 0, 0, 0, 0, 0, 0, 0x01}};
    std::array<std::uint8_t, 16> outside{{0x20, 0x01, 0x0D, 0xB9, 0, 0, 0, 0,
                                          0, 0, 0, 0, 0, 0, 0, 0x01}};
    MPGRE_CHECK(mpgre::ipv6PrefixContains(prefix, inside));
    MPGRE_CHECK(!mpgre::ipv6PrefixContains(prefix, outside));

    mpgre::Ipv6Prefix mapped;
    MPGRE_CHECK(mpgre::parseIpv6Prefix("::ffff:192.0.2.1/128", mapped));
    MPGRE_CHECK_EQ(mapped.address[10], 0xFFU);
    MPGRE_CHECK_EQ(mapped.address[11], 0xFFU);
    MPGRE_CHECK_EQ(mapped.address[12], 192U);
    MPGRE_CHECK_EQ(mapped.address[15], 1U);

    mpgre::Ipv6Prefix bad;
    MPGRE_CHECK(!mpgre::parseIpv6Prefix("2001:db8::/129", bad));
    MPGRE_CHECK(!mpgre::parseIpv6Prefix("2001:db8:::1", bad));
}

MPGRE_TEST(authority_configuration_validation) {
    mpgre::Authority authority;

    MPGRE_CHECK(!authority.addVpnLabel(1U, 1001U)); // unknown tenant
    MPGRE_CHECK(authority.addTenant(1U, "tenant-a"));
    MPGRE_CHECK(!authority.addVpnLabel(1U, 1U)); // RFC 3032 reserved label
    MPGRE_CHECK(authority.addVpnLabel(1U, 1001U));
    MPGRE_CHECK(authority.addTenant(2U, "tenant-b"));
    MPGRE_CHECK(!authority.addVpnLabel(2U, 1001U)); // label owned by VRF 1
    MPGRE_CHECK(authority.addVpnLabel(2U, 2002U));

    MPGRE_CHECK(!authority.addSourcePrefixV4(1U, "not-a-cidr"));
    MPGRE_CHECK(authority.addSourcePrefixV4(1U, "10.0.0.0/24"));
    MPGRE_CHECK(!authority.addTunnel(ipv4(1, 2, 3, 4), 1U, 999U)); // bad VRF
    MPGRE_CHECK(authority.addTunnel(ipv4(1, 2, 3, 4), 1U, 1U));
    MPGRE_CHECK(!authority.addTunnel(ipv4(1, 2, 3, 4), 1U, 1U)); // dup tuple

    MPGRE_CHECK_EQ(authority.tenantCount(), 2U);
    MPGRE_CHECK_EQ(authority.tunnelCount(), 1U);
    MPGRE_CHECK_EQ(authority.labelOwner(1001U), 1U);
    MPGRE_CHECK_EQ(authority.labelOwner(2002U), 2U);
    MPGRE_CHECK_EQ(authority.labelOwner(99999U), mpgre::kNoVrf);

    const std::uint8_t inside[4] = {10U, 0U, 0U, 5U};
    const std::uint8_t outside[4] = {8U, 8U, 8U, 8U};
    MPGRE_CHECK(authority.sourceAllowed(1U, 4U, inside));
    MPGRE_CHECK(!authority.sourceAllowed(1U, 4U, outside));
    MPGRE_CHECK(authority.findTunnel(ipv4(1, 2, 3, 4), 1U) != nullptr);
    MPGRE_CHECK(authority.findTunnel(ipv4(1, 2, 3, 5), 1U) == nullptr);
}

MPGRE_TEST(replay_window_detects_duplicates_and_window_edge) {
    mpgre::ReplayWindow window(64U);

    MPGRE_CHECK(window.accept(100U) == mpgre::ReplayDecision::Accepted);
    MPGRE_CHECK(window.accept(100U) == mpgre::ReplayDecision::Duplicate);
    MPGRE_CHECK(window.accept(101U) == mpgre::ReplayDecision::Accepted);
    MPGRE_CHECK(window.accept(105U) == mpgre::ReplayDecision::Accepted);
    MPGRE_CHECK(window.accept(103U) == mpgre::ReplayDecision::Accepted); // late
    MPGRE_CHECK(window.accept(103U) == mpgre::ReplayDecision::Duplicate);
    MPGRE_CHECK(window.accept(50U) == mpgre::ReplayDecision::Accepted); // in window
    MPGRE_CHECK(window.accept(40U) == mpgre::ReplayDecision::OutsideWindow);
}

MPGRE_TEST(replay_window_handles_32bit_wrap) {
    mpgre::ReplayWindow window(64U);

    MPGRE_CHECK(window.accept(0xFFFFFFFEU) == mpgre::ReplayDecision::Accepted);
    MPGRE_CHECK(window.accept(0xFFFFFFFFU) == mpgre::ReplayDecision::Accepted);
    MPGRE_CHECK(window.accept(0U) == mpgre::ReplayDecision::Accepted); // wrap
    MPGRE_CHECK(window.accept(0U) == mpgre::ReplayDecision::Duplicate);
    MPGRE_CHECK(window.accept(0xFFFFFFFEU) == mpgre::ReplayDecision::Duplicate);
    MPGRE_CHECK(window.accept(0xFFFFFFFDU) == mpgre::ReplayDecision::Accepted);
}

MPGRE_TEST(verifier_rejects_replayed_gre_sequence) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Verifier verifier(authority);

    PacketSpec first = goldenSpec();
    first.gre.sequence = 1U;
    std::vector<std::uint8_t> packet1 = buildPacket(first);
    MPGRE_CHECK_ERROR(verifier.verify(packet1), mpgre::VerifyError::Ok);

    // Exact retransmission of the same frame.
    MPGRE_CHECK_ERROR(verifier.verify(packet1),
                      mpgre::VerifyError::ReplayDuplicate);

    PacketSpec second = goldenSpec();
    second.gre.sequence = 2U;
    MPGRE_CHECK_ERROR(verifier.verify(buildPacket(second)),
                      mpgre::VerifyError::Ok);

    // Sequence 1 is still inside the window and already seen.
    MPGRE_CHECK_ERROR(verifier.verify(buildPacket(first)),
                      mpgre::VerifyError::ReplayDuplicate);

    PacketSpec ahead = goldenSpec();
    ahead.gre.sequence = 7U;
    MPGRE_CHECK_ERROR(verifier.verify(buildPacket(ahead)),
                      mpgre::VerifyError::Ok);

    PacketSpec late = goldenSpec();
    late.gre.sequence = 6U;
    MPGRE_CHECK_ERROR(verifier.verify(buildPacket(late)),
                      mpgre::VerifyError::Ok);
    MPGRE_CHECK_ERROR(verifier.verify(buildPacket(late)),
                      mpgre::VerifyError::ReplayDuplicate);

    verifier.resetReplay();
    MPGRE_CHECK_ERROR(verifier.verify(buildPacket(first)),
                      mpgre::VerifyError::Ok);
}

MPGRE_TEST(verifier_keyless_tunnel_uses_label_tenant_when_policy_allows) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Policy policy;
    policy.requireGreKey = false;
    mpgre::Verifier verifier(authority, policy);

    PacketSpec spec = goldenSpec();
    spec.gre.kPresent = false;
    spec.gre.sPresent = false;

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::Ok);
    MPGRE_CHECK_EQ(result.packet.matchedVrf, 100U);
    MPGRE_CHECK(!result.packet.greK);
    MPGRE_CHECK(!result.packet.greS);
}

MPGRE_TEST(policy_can_disable_prefix_check_for_structural_only_audit) {
    mpgre::Authority authority = goldenAuthority();
    mpgre::Policy policy;
    policy.verifyInnerSourcePrefix = false;
    mpgre::Verifier verifier(authority, policy);

    PacketSpec spec = goldenSpec();
    spec.inner.sourceV4 = ipv4(203, 0, 113, 55); // would fail prefix binding

    mpgre::VerificationResult result = verifier.verify(buildPacket(spec));
    MPGRE_CHECK_ERROR(result, mpgre::VerifyError::Ok);
}
