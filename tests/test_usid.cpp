#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

using namespace srv6;

namespace {

const Ipv6Address kSource = th::v6("2001:db8:ffff::1");
const Ipv6Address kLocator = th::v6("2001:db8::");
constexpr unsigned kLocatorBits = 32u;

const Ipv6Address kC1 =
    th::makeCarrier(kLocator, kLocatorBits, {0x1111u, 0x2222u, 0x3333u});
const Ipv6Address kC2 =
    th::makeCarrier(kLocator, kLocatorBits, {0x4444u, 0x5555u});

std::vector<std::uint16_t> micros(const Ipv6Address& address) {
    return th::microsOf(address, kLocatorBits);
}

Ipv6Address destinationOf(const Packet& packet) {
    return Ipv6Address::fromBytes(packet.bytes().data() + 24u);
}

Bytes srhSlice(const Packet& packet, std::size_t length) {
    return Bytes(packet.bytes().begin() + 40,
                 packet.bytes().begin() + 40 + static_cast<Bytes::difference_type>(length));
}

}  // namespace

TEST(un_shift_within_container_does_not_touch_srh) {
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.0.0.9", 64, {1u});
    const Bytes srh = th::srh({kC2}, 4u, 1u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", kC1));
    const Bytes srh_before = srhSlice(packet, srh.size());
    const std::size_t payload_before = readBe16(packet.bytes().data() + 4u);

    Router router;
    REQUIRE(router.sidTable().add(kLocator, kLocatorBits, Behavior::uN(kLocatorBits)));
    const Outcome outcome = router.process(packet);

    REQUIRE(outcome.forwarded());
    CHECK(outcome.next_hop == destinationOf(packet));
    CHECK(micros(destinationOf(packet)) ==
          (std::vector<std::uint16_t>{0x2222u, 0x3333u, 0u, 0u, 0u, 0u}));
    CHECK(srhSlice(packet, srh.size()) == srh_before);
    CHECK(packet.bytes()[40u + 3u] == 1u);  // Segments Left untouched
    CHECK(readBe16(packet.bytes().data() + 4u) == payload_before);
    CHECK(ipv6HopLimit(packet) == 63u);
}

TEST(un_switches_container_when_carrier_exhausted) {
    const Ipv6Address c1 = th::makeCarrier(kLocator, kLocatorBits, {0x1111u, 0x2222u});
    const Ipv6Address c2 = th::makeCarrier(kLocator, kLocatorBits, {0x3333u, 0x4444u});
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.0.0.9", 64);
    const Bytes srh = th::srh({c2}, 4u, 1u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", c1));
    const Bytes srh_before = srhSlice(packet, srh.size());

    Router router;
    REQUIRE(router.sidTable().add(kLocator, kLocatorBits, Behavior::uN(kLocatorBits)));

    REQUIRE(router.process(packet).forwarded());
    CHECK(micros(destinationOf(packet)) ==
          (std::vector<std::uint16_t>{0x2222u, 0u, 0u, 0u, 0u, 0u}));
    CHECK(packet.bytes()[40u + 3u] == 1u);
    CHECK(srhSlice(packet, srh.size()) == srh_before);

    REQUIRE(router.process(packet).forwarded());
    CHECK(destinationOf(packet) == c2);
    CHECK(packet.bytes()[40u + 3u] == 0u);

    const Bytes srh_after_switch = srhSlice(packet, srh.size());
    REQUIRE(router.process(packet).forwarded());
    CHECK(micros(destinationOf(packet)) ==
          (std::vector<std::uint16_t>{0x4444u, 0u, 0u, 0u, 0u, 0u}));
    CHECK(packet.bytes()[40u + 3u] == 0u);
    CHECK(srhSlice(packet, srh.size()) == srh_after_switch);

    const Outcome end = router.process(packet);
    REQUIRE(end.dropped());
    CHECK(end.error == ErrorCode::NoNextSegment);
}

TEST(un_full_container_list_switch) {
    const Ipv6Address c1 = th::makeCarrier(kLocator, kLocatorBits, {0x1111u, 0x2222u});
    const Ipv6Address c2 = th::makeCarrier(kLocator, kLocatorBits, {0x3333u, 0x4444u});
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.0.0.9", 64);
    const Bytes srh = th::srh({c2, c1}, 4u, 1u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", c1));

    Router router;
    REQUIRE(router.sidTable().add(kLocator, kLocatorBits, Behavior::uN(kLocatorBits)));
    REQUIRE(router.process(packet).forwarded());
    CHECK(micros(destinationOf(packet))[0] == 0x2222u);
    CHECK(packet.bytes()[40u + 3u] == 1u);

    REQUIRE(router.process(packet).forwarded());
    CHECK(destinationOf(packet) == c2);
    CHECK(packet.bytes()[40u + 3u] == 0u);
}

TEST(un_container_sequence_is_seamless) {
    const Ipv6Address c1 =
        th::makeCarrier(kLocator, kLocatorBits, {1u, 2u, 3u});
    const Ipv6Address c2 =
        th::makeCarrier(kLocator, kLocatorBits, {4u, 5u});
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.0.0.9", 64);
    const Bytes srh = th::srh({c2}, 4u, 1u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", c1));

    Router router;
    REQUIRE(router.sidTable().add(kLocator, kLocatorBits, Behavior::uN(kLocatorBits)));

    std::vector<std::uint16_t> seen;
    for (int step = 0; step < 10; ++step) {
        const Outcome outcome = router.process(packet);
        if (outcome.dropped()) {
            CHECK(outcome.error == ErrorCode::NoNextSegment);
            break;
        }
        REQUIRE(outcome.forwarded());
        seen.push_back(micros(destinationOf(packet))[0]);
    }

    CHECK(seen == (std::vector<std::uint16_t>{2u, 3u, 4u, 5u}));
}

TEST(un_psp_pops_srh_at_container_boundary) {
    const Ipv6Address c1 = th::makeCarrier(kLocator, kLocatorBits, {0x1111u});
    const Ipv6Address c2 = th::makeCarrier(kLocator, kLocatorBits, {0x2222u, 0x3333u});

    Bytes hop_by_hop(8u, 0u);
    hop_by_hop[0] = 43u;
    const Bytes srh = th::srh({c2}, 4u, 1u);
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.0.0.9", 64);
    Bytes body = hop_by_hop;
    body.insert(body.end(), srh.begin(), srh.end());
    body.insert(body.end(), inner.begin(), inner.end());
    Packet packet(buildIpv6Packet(0u, 64u, kSource, c1, body));

    const std::size_t old_payload = readBe16(packet.bytes().data() + 4u);
    Router router;
    REQUIRE(router.sidTable().add(
        kLocator, kLocatorBits, Behavior::uN(kLocatorBits, true)));
    const Outcome outcome = router.process(packet);

    REQUIRE(outcome.forwarded());
    CHECK(destinationOf(packet) == c2);
    CHECK(packet.bytes()[40u] == 4u);  // HBH.NextHeader := SRH.NextHeader
    CHECK(readBe16(packet.bytes().data() + 4u) == old_payload - srh.size());
    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    CHECK(!parsed.packet.has_srh);
}

TEST(un_terminal_usp_delivers) {
    const Ipv6Address c1 = th::makeCarrier(kLocator, kLocatorBits, {0x1111u});
    const Ipv6Address c2 = th::makeCarrier(kLocator, kLocatorBits, {0x2222u});
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.0.0.9", 64);
    const Bytes srh = th::srh({c2}, 4u, 0u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", c1));

    Router router;
    REQUIRE(router.sidTable().add(
        kLocator, kLocatorBits, Behavior::uN(kLocatorBits, false, true)));
    const Outcome outcome = router.process(packet);
    REQUIRE(outcome.delivered());
    CHECK(outcome.upper_layer_protocol == 4u);
    CHECK(!parse(packet).packet.has_srh);
}

TEST(un_rejects_bad_locator_width) {
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.0.0.9", 64);
    const Bytes srh = th::srh({kC2}, 4u, 1u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", kC1));

    Router router;
    REQUIRE(router.sidTable().add(kLocator, kLocatorBits, Behavior::uN(120u)));
    const Outcome outcome = router.process(packet);
    REQUIRE(outcome.dropped());
    CHECK(outcome.error == ErrorCode::InvalidBehavior);
}

TEST(un_final_micro_segment_dispatches_to_more_specific_dt4) {
    const Ipv6Address carrier =
        th::makeCarrier(kLocator, kLocatorBits, {0x1111u, 0x2222u});
    const Ipv6Address final_sid =
        th::makeCarrier(kLocator, kLocatorBits, {0x2222u});

    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.7.7.7", 64, {0x42u});
    Packet packet(buildIpv6Packet(4u, 64u, kSource, carrier, inner));

    Router router;
    REQUIRE(router.sidTable().add(kLocator, kLocatorBits, Behavior::uN(kLocatorBits)));
    REQUIRE(router.sidTable().add(final_sid, 128u, Behavior::endDt4(10u)));
    Ipv4Route route;
    route.next_hop = th::v4("192.0.2.77");
    route.interface_id = 9u;
    REQUIRE(router.vrfTable().getOrCreate(10u).ipv4.insert(
        th::v4("10.0.0.0").data, 8u, route));

    const Outcome shifted = router.process(packet);
    REQUIRE(shifted.forwarded());
    CHECK(destinationOf(packet) == final_sid);

    const Outcome decapsulated = router.process(packet);
    REQUIRE(decapsulated.forwarded());
    CHECK(decapsulated.next_hop_is_ipv4);
    CHECK(decapsulated.next_hop4 == th::v4("192.0.2.77"));
    CHECK(packet.size() == inner.size());
    CHECK(packet.bytes()[8] == 63u);
}
