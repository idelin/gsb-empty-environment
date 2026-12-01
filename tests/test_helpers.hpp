#ifndef MPGRE_TEST_HELPERS_HPP
#define MPGRE_TEST_HELPERS_HPP

#include "mpgre/mpgre.hpp"
#include "packet_builder.hpp"
#include "test_framework.hpp"

namespace mpgre_test {

// Tenant 100 ("tenant-a") owns VPN label 1001 and prefixes 10.0.0.0/24 and
// 2001:db8::/64. Its GRE tunnel is (198.51.100.1, key 0x11223344).
inline mpgre::Authority goldenAuthority() {
    mpgre::Authority authority;
    MPGRE_CHECK(authority.addTenant(100U, "tenant-a"));
    MPGRE_CHECK(authority.addVpnLabel(100U, 1001U));
    MPGRE_CHECK(authority.addSourcePrefixV4(100U, "10.0.0.0/24"));
    MPGRE_CHECK(authority.addSourcePrefixV6(100U, "2001:db8::/64"));
    MPGRE_CHECK(authority.addTunnel(ipv4(198, 51, 100, 1), 0x11223344U, 100U,
                                   false));
    return authority;
}

// Compliant MPLS-over-GRE frame: C/K/S all present, valid checksum, a
// transport label (20001, non-bottom) plus the tenant VPN label 1001 (bottom),
// carrying a plain inner IPv4 UDP packet from 10.0.0.7.
inline PacketSpec goldenSpec() {
    PacketSpec spec;
    spec.labels = {LabelSpec{20001U, 0U, 64U, false},
                   LabelSpec{1001U, 0U, 64U, true}};
    spec.inner.sourceV4 = ipv4(10, 0, 0, 7);
    spec.gre.sequence = 1U;
    return spec;
}

} // namespace mpgre_test

#endif // MPGRE_TEST_HELPERS_HPP
