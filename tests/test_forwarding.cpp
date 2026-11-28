#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>

using namespace srv6;

namespace {

const Ipv6Address kSource = th::v6("2001:db8:ffff::1");
const Ipv6Address kS1 = th::v6("2001:db8:1::1");
const Ipv6Address kS2 = th::v6("2001:db8:2::1");
const Ipv6Address kS3 = th::v6("2001:db8:3::1");
const Ipv6Address kN2 = th::v6("2001:db8:ff::2");
const Ipv6Address kN3 = th::v6("2001:db8:ff::3");

void addRoute(Router& router, const Ipv6Address& prefix, unsigned length,
              const Ipv6Address& next_hop, std::uint32_t interface_id) {
    Ipv6Route route;
    route.next_hop = next_hop;
    route.interface_id = interface_id;
    REQUIRE(router.globalFib().insert(prefix.data, length, route));
}

Bytes fullSrhPayload(const std::vector<Ipv6Address>& wire_order, std::uint8_t next_header,
                     std::uint8_t segments_left) {
    return th::srh(wire_order, next_header, segments_left);
}

}  // namespace

TEST(end_advances_segment_and_forwards) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64, {9u});
    const Bytes srh = fullSrhPayload({kS3, kS2, kS1}, 4u, 2u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1"));

    Router r1;
    REQUIRE(r1.sidTable().add(kS1, 128u, Behavior::end()));
    addRoute(r1, kS2, 128u, kN2, 11u);

    const Outcome o1 = r1.process(packet);
    REQUIRE(o1.forwarded());
    CHECK(o1.next_hop == kN2);
    CHECK(o1.out_interface == 11u);
    CHECK(ipv6HopLimit(packet) == 63u);

    const ParseResult p1 = parse(packet);
    REQUIRE(p1.ok);
    REQUIRE(p1.packet.has_srh);
    CHECK(p1.packet.destination == kS2);
    CHECK(p1.packet.srh.segments_left == 1u);

    Router r2;
    REQUIRE(r2.sidTable().add(kS2, 128u, Behavior::end()));
    addRoute(r2, kS3, 128u, kN3, 12u);
    const Outcome o2 = r2.process(packet);
    REQUIRE(o2.forwarded());
    CHECK(o2.next_hop == kN3);

    const ParseResult p2 = parse(packet);
    REQUIRE(p2.ok);
    CHECK(p2.packet.destination == kS3);
    CHECK(p2.packet.srh.segments_left == 0u);

    Router r3;
    REQUIRE(r3.sidTable().add(kS3, 128u, Behavior::end()));
    const Outcome o3 = r3.process(packet);
    REQUIRE(o3.delivered());
    CHECK(o3.upper_layer_protocol == 4u);
    // The ultimate segment delivers locally; only the two forwarding hops
    // decrement the Hop Limit.
    CHECK(ipv6HopLimit(packet) == 62u);
}

TEST(endx_uses_adjacency) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);
    const Bytes srh = th::srh({kS2, kS1}, 4u, 1u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1"));

    Router router;
    REQUIRE(router.sidTable().add(kS1, 128u, Behavior::endX(kN2, 21u)));
    const Outcome outcome = router.process(packet);

    REQUIRE(outcome.forwarded());
    CHECK(outcome.next_hop == kN2);
    CHECK(outcome.out_interface == 21u);
    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    CHECK(parsed.packet.destination == kS2);
    CHECK(parsed.packet.srh.segments_left == 0u);
}

TEST(endx_psp_strips_srh_at_penultimate_hop) {
    Bytes hop_by_hop(8u, 0u);
    hop_by_hop[0] = 43u;  // Next Header: SRH

    const Bytes srh = th::srh({kS3, kS2}, 4u, 1u);
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64, {0x11u, 0x22u});
    Bytes body = hop_by_hop;
    body.insert(body.end(), srh.begin(), srh.end());
    body.insert(body.end(), inner.begin(), inner.end());
    Packet packet(buildIpv6Packet(0u, 64u, kSource, kS2, body));

    const std::size_t old_size = packet.size();
    const std::size_t old_payload = readBe16(packet.bytes().data() + 4u);

    Router router;
    REQUIRE(router.sidTable().add(kS2, 128u, Behavior::endX(kN3, 33u, true)));
    const Outcome outcome = router.process(packet);

    REQUIRE(outcome.forwarded());
    CHECK(outcome.next_hop == kN3);
    CHECK(outcome.out_interface == 33u);
    CHECK(ipv6HopLimit(packet) == 63u);
    CHECK(packet.size() == old_size - srh.size());
    CHECK(readBe16(packet.bytes().data() + 4u) == old_payload - srh.size());
    CHECK(packet.bytes()[40u] == 4u);  // HBH.NextHeader := SRH.NextHeader

    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    CHECK(!parsed.packet.has_srh);
    REQUIRE(parsed.packet.ext_headers.size() == 1u);
    CHECK(parsed.packet.ext_headers[0].protocol == 0u);
    CHECK(parsed.packet.ext_headers[0].next_header == 4u);
    CHECK(parsed.packet.destination == kS3);
    CHECK(parsed.packet.upper_layer_protocol == 4u);
}

TEST(psp_does_not_pop_when_not_penultimate) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);
    const Bytes srh = th::srh({kS3, kS2, kS1}, 4u, 2u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1"));

    Router router;
    REQUIRE(router.sidTable().add(kS1, 128u, Behavior::endX(kN2, 44u, true)));
    const Outcome outcome = router.process(packet);

    REQUIRE(outcome.forwarded());
    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    CHECK(parsed.packet.has_srh);
    CHECK(parsed.packet.srh.segments_left == 1u);
    CHECK(parsed.packet.destination == kS2);
}

TEST(end_psp_without_cross_connect_uses_fib) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);
    const Bytes srh = th::srh({kS2, kS1}, 4u, 1u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1"));

    Router router;
    REQUIRE(router.sidTable().add(kS1, 128u, Behavior::end(true)));
    addRoute(router, kS2, 128u, kN2, 55u);
    const Outcome outcome = router.process(packet);

    REQUIRE(outcome.forwarded());
    CHECK(outcome.next_hop == kN2);
    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    CHECK(!parsed.packet.has_srh);
    CHECK(parsed.packet.destination == kS2);
}

TEST(usp_pops_srh_at_ultimate_segment) {
    Bytes hop_by_hop(8u, 0u);
    hop_by_hop[0] = 43u;
    const Bytes srh = th::srh({kS3, kS2, kS1}, 4u, 0u);
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);
    Bytes body = hop_by_hop;
    body.insert(body.end(), srh.begin(), srh.end());
    body.insert(body.end(), inner.begin(), inner.end());
    Packet packet(buildIpv6Packet(0u, 64u, kSource, kS3, body));

    const std::uint8_t before = ipv6HopLimit(packet);
    Router router;
    REQUIRE(router.sidTable().add(kS3, 128u, Behavior::end(false, true)));
    const Outcome outcome = router.process(packet);

    REQUIRE(outcome.delivered());
    CHECK(outcome.upper_layer_protocol == 4u);
    CHECK(ipv6HopLimit(packet) == before);
    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    CHECK(!parsed.packet.has_srh);
    CHECK(packet.bytes()[40u] == 4u);
}

TEST(hop_limit_expiry_returns_icmpv6_time_exceeded) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);
    const Bytes srh = th::srh({kS2, kS1}, 4u, 1u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1", 1u));

    Router router;
    REQUIRE(router.sidTable().add(kS1, 128u, Behavior::endX(kN2, 1u)));
    const Outcome outcome = router.process(packet);

    REQUIRE(outcome.dropped());
    CHECK(outcome.time_exceeded);
    CHECK(outcome.icmp_version == 6u);
    CHECK(outcome.icmp_type == 3u);
    CHECK(outcome.icmp_code == 0u);
    CHECK(outcome.error == ErrorCode::HopLimitExpired);
}

TEST(hop_limit_expiry_can_build_icmpv6_time_exceeded) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64, {1u, 2u, 3u});
    const Bytes srh = th::srh({kS2, kS1}, 4u, 1u);
    const Bytes original =
        th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1", 1u);

    Packet packet(original);
    Router router;
    REQUIRE(router.sidTable().add(kS1, 128u, Behavior::endX(kN2, 1u)));
    REQUIRE(router.process(packet).time_exceeded);

    const Ipv6Address router_address = th::v6("2001:db8:1::ff");
    Packet icmp(buildIcmpv6TimeExceeded(Packet(original), router_address, kSource));
    const ParseResult parsed = parse(icmp);
    REQUIRE(parsed.ok);
    CHECK(parsed.packet.first_next_header == 58u);
    CHECK(parsed.packet.upper_layer_protocol == 58u);
    const std::uint8_t* message = icmp.bytes().data() + parsed.packet.upper_layer_offset;
    CHECK(message[0] == 3u);
    CHECK(message[1] == 0u);
    CHECK(verifyIcmpv6Checksum(icmp));
    CHECK(icmp.size() == 48u + original.size());
    CHECK(std::equal(original.begin(), original.end(), icmp.bytes().begin() + 48));

    Packet truncated(buildIcmpv6TimeExceeded(Packet(original), router_address, kSource, 16u));
    CHECK(truncated.size() == 48u + 16u);
    CHECK(verifyIcmpv6Checksum(truncated));
}

TEST(psp_rewrites_ipv6_next_header_when_srh_is_first) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);
    const Bytes srh = th::srh({kS2, kS1}, 4u, 1u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1"));
    const std::size_t old_size = packet.size();
    const std::size_t old_payload = readBe16(packet.bytes().data() + 4u);

    Router router;
    REQUIRE(router.sidTable().add(kS1, 128u, Behavior::end(true)));
    addRoute(router, kS2, 128u, kN2, 6u);
    const Outcome outcome = router.process(packet);
    REQUIRE(outcome.forwarded());
    CHECK(packet.bytes()[6] == 4u);
    CHECK(packet.size() == old_size - srh.size());
    CHECK(readBe16(packet.bytes().data() + 4u) == old_payload - srh.size());

    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    CHECK(!parsed.packet.has_srh);
    CHECK(parsed.packet.first_next_header == 4u);
    CHECK(parsed.packet.upper_layer_protocol == 4u);
    CHECK(parsed.packet.destination == kS2);
}

TEST(end_dt4_decapsulates_and_forwards_in_vrf) {
    const Bytes inner = th::ipv4Packet("198.51.100.7", "10.1.2.3", 64, {0xaau, 0xbbu});
    const Bytes srh = th::srh({kS3}, 4u, 0u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:3::1"));

    Router router;
    REQUIRE(router.sidTable().add(kS3, 128u, Behavior::endDt4(100u)));
    Ipv4Route route;
    route.next_hop = th::v4("192.0.2.1");
    route.interface_id = 7u;
    REQUIRE(router.vrfTable().getOrCreate(100u).ipv4.insert(
        th::v4("10.0.0.0").data, 8u, route));

    const Outcome outcome = router.process(packet);
    REQUIRE(outcome.forwarded());
    CHECK(outcome.next_hop_is_ipv4);
    CHECK(outcome.next_hop4 == th::v4("192.0.2.1"));
    CHECK(outcome.out_interface == 7u);

    REQUIRE(packet.size() == inner.size());
    CHECK(packet.bytes()[0] == 0x45u);
    CHECK(packet.bytes()[8] == 63u);  // inner TTL decremented
    CHECK(Ipv4Address::fromBytes(packet.bytes().data() + 16u) == th::v4("10.1.2.3"));

    std::uint32_t checksum_sum = 0;
    for (std::size_t i = 0; i < 20u; i += 2u) {
        checksum_sum += readBe16(packet.bytes().data() + i);
    }
    while ((checksum_sum >> 16) != 0u) {
        checksum_sum = (checksum_sum & 0xFFFFu) + (checksum_sum >> 16);
    }
    CHECK(checksum_sum == 0xFFFFu);
}

TEST(end_dt4_without_vrf_route_drops) {
    const Bytes inner = th::ipv4Packet("198.51.100.7", "10.1.2.3", 64);
    const Bytes srh = th::srh({kS3}, 4u, 0u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:3::1"));

    Router router;
    REQUIRE(router.sidTable().add(kS3, 128u, Behavior::endDt4(100u)));
    const Outcome outcome = router.process(packet);
    CHECK(outcome.dropped());
    CHECK(outcome.error == ErrorCode::NoRoute);
}

TEST(end_dt4_inner_ttl_expiry) {
    const Bytes inner = th::ipv4Packet("198.51.100.7", "10.1.2.3", 1u);
    const Bytes srh = th::srh({kS3}, 4u, 0u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:3::1"));

    Router router;
    REQUIRE(router.sidTable().add(kS3, 128u, Behavior::endDt4(100u)));
    const Outcome outcome = router.process(packet);
    REQUIRE(outcome.dropped());
    CHECK(outcome.time_exceeded);
    CHECK(outcome.icmp_version == 4u);
    CHECK(outcome.icmp_type == 11u);
    CHECK(outcome.icmp_code == 0u);
}

TEST(end_dt6_decapsulates_and_forwards_in_vrf) {
    const Bytes inner = th::ipv6Packet("2001:db8:aaaa::1", "2001:db8:bbbb::9", 64, {1u});
    const Bytes srh = th::srh({kS3}, 41u, 0u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:3::1"));

    Router router;
    REQUIRE(router.sidTable().add(kS3, 128u, Behavior::endDt6(200u)));
    Ipv6Route route;
    route.next_hop = kN3;
    route.interface_id = 8u;
    REQUIRE(router.vrfTable().getOrCreate(200u).ipv6.insert(
        th::v6("2001:db8:bbbb::").data, 48u, route));

    const Outcome outcome = router.process(packet);
    REQUIRE(outcome.forwarded());
    CHECK(outcome.next_hop == kN3);
    CHECK(outcome.out_interface == 8u);
    REQUIRE(packet.size() == inner.size());
    CHECK(packet.bytes()[7] == 63u);
}

TEST(end_dt_requires_segments_left_zero) {
    const Bytes inner = th::ipv4Packet("198.51.100.7", "10.1.2.3", 64);
    const Bytes srh = th::srh({kS3, kS2}, 4u, 1u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:3::1"));

    Router router;
    REQUIRE(router.sidTable().add(kS3, 128u, Behavior::endDt4(100u)));
    const Outcome outcome = router.process(packet);
    REQUIRE(outcome.dropped());
    CHECK(outcome.error == ErrorCode::UnexpectedSegmentsLeft);
}

TEST(engine_rejects_malformed_segments_left) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);

    const Bytes two_beyond = th::srh({kS2}, 4u, 2u);
    Packet p1(th::outerWithSrh(two_beyond, inner, "2001:db8:ffff::1", "2001:db8:1::1"));
    Router router;
    REQUIRE(router.sidTable().add(kS1, 128u, Behavior::end()));
    const Outcome o1 = router.process(p1);
    REQUIRE(o1.dropped());
    CHECK(o1.error == ErrorCode::SegmentsLeftExceedsLastEntry);

    const Bytes three = th::srh({kS2, kS1}, 4u, 3u);
    Packet p2(th::outerWithSrh(three, inner, "2001:db8:ffff::1", "2001:db8:1::1"));
    const Outcome o2 = router.process(p2);
    REQUIRE(o2.dropped());
    CHECK(o2.error == ErrorCode::SegmentsLeftExceedsLastEntry);
}

TEST(engine_accepts_reduced_first_hop) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);
    const Bytes srh = th::srh({kS3, kS2}, 4u, 2u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1"));

    Router router;
    REQUIRE(router.sidTable().add(kS1, 128u, Behavior::end()));
    addRoute(router, kS2, 128u, kN2, 2u);
    const Outcome outcome = router.process(packet);
    REQUIRE(outcome.forwarded());
    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    CHECK(parsed.packet.destination == kS2);
    CHECK(parsed.packet.srh.segments_left == 1u);
}

TEST(plain_ipv6_forwarding_and_local_delivery) {
    const Bytes payload{1u, 2u, 3u};
    Packet packet(buildIpv6Packet(59u, 64u, kSource, kS1, payload));

    Router router;
    addRoute(router, kS1, 128u, kN2, 3u);
    const Outcome forwarded = router.process(packet);
    REQUIRE(forwarded.forwarded());
    CHECK(forwarded.next_hop == kN2);
    CHECK(ipv6HopLimit(packet) == 63u);

    Packet local(buildIpv6Packet(59u, 64u, kSource, kS3, payload));
    Router router2;
    router2.addLocalAddress(kS3);
    const Outcome delivered = router2.process(local);
    REQUIRE(delivered.delivered());
    CHECK(delivered.upper_layer_protocol == 59u);
    CHECK(ipv6HopLimit(local) == 64u);
}
