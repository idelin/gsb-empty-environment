#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

using namespace srv6;

namespace {

const Ipv6Address kSource = th::v6("2001:db8:ffff::1");
const Ipv6Address kHeadend = th::v6("2001:db8:100::1");
const Ipv6Address kS1 = th::v6("2001:db8:1::1");
const Ipv6Address kS2 = th::v6("2001:db8:2::1");
const Ipv6Address kS3 = th::v6("2001:db8:3::1");
const Ipv6Address kN1 = th::v6("2001:db8:ff::1");
const Ipv6Address kN2 = th::v6("2001:db8:ff::2");
const Ipv6Address kN3 = th::v6("2001:db8:ff::3");

void addRoute(Router& router, const Ipv6Address& prefix, unsigned length,
              const Ipv6Address& next_hop, std::uint32_t interface_id) {
    Ipv6Route route;
    route.next_hop = next_hop;
    route.interface_id = interface_id;
    REQUIRE(router.globalFib().insert(prefix.data, length, route));
}

bool containsBytes(const Bytes& haystack, const Bytes& needle) {
    return std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end()) !=
           haystack.end();
}

}  // namespace

TEST(h_encaps_full_constructs_complete_srh) {
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.9.9.9", 64, {0x01u, 0x02u});
    Packet packet(inner);

    Behavior behavior = Behavior::hEncaps({kS1, kS2, kS3});
    behavior.outer_source = kHeadend;
    behavior.hop_limit = 60u;
    behavior.traffic_class = 0x2Eu;
    behavior.flow_label = 0x12345u;
    behavior.tag = 0xABCDu;

    Router router;
    addRoute(router, kS1, 128u, kN1, 1u);
    const Outcome outcome = router.encapsulate(packet, behavior);
    REQUIRE(outcome.forwarded());
    CHECK(outcome.next_hop == kN1);

    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    CHECK(parsed.packet.has_srh);
    CHECK(parsed.packet.destination == kS1);
    CHECK(parsed.packet.hop_limit == 60u);
    CHECK(parsed.packet.ext_headers.size() == 1u);
    CHECK(parsed.packet.srh.segments_left == 2u);
    CHECK(parsed.packet.srh.last_entry == 2u);
    CHECK(parsed.packet.srh.total_length == 56u);
    CHECK(parsed.packet.srh.tag == 0xABCDu);
    CHECK(readSegment(packet, parsed.packet.srh, 0u) == kS3);
    CHECK(readSegment(packet, parsed.packet.srh, 1u) == kS2);
    CHECK(readSegment(packet, parsed.packet.srh, 2u) == kS1);
    CHECK(parsed.packet.upper_layer_offset == 40u + 56u);
    CHECK(parsed.packet.upper_layer_protocol == 4u);
    CHECK(readBe16(packet.bytes().data() + 4u) == 56u + inner.size());

    const std::uint32_t first_word = readBe32(packet.bytes().data());
    CHECK((first_word >> 28) == 6u);
    CHECK(((first_word >> 20) & 0xFFu) == 0x2Eu);
    CHECK((first_word & 0xFFFFFu) == 0x12345u);

    CHECK(std::equal(inner.begin(), inner.end(),
                     packet.bytes().begin() + 40 + 56));
}

TEST(h_encaps_red_omits_first_sid_from_srh) {
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.9.9.9", 64);
    Packet packet(inner);

    Behavior behavior = Behavior::hEncapsRed({kS1, kS2, kS3});
    behavior.outer_source = kHeadend;
    Router router;
    addRoute(router, kS1, 128u, kN1, 1u);

    const Outcome outcome = router.encapsulate(packet, behavior);
    REQUIRE(outcome.forwarded());
    CHECK(outcome.next_hop == kN1);

    ParseOptions options;
    options.srh_mode = SrhValidationMode::AllowReducedFirstHop;
    const ParseResult parsed = parse(packet, options);
    REQUIRE(parsed.ok);
    CHECK(parsed.packet.has_srh);
    CHECK(parsed.packet.srh.reduced_first_hop);
    CHECK(parsed.packet.destination == kS1);
    CHECK(parsed.packet.srh.segments_left == 2u);
    CHECK(parsed.packet.srh.last_entry == 1u);
    CHECK(parsed.packet.srh.total_length == 40u);
    CHECK(readSegment(packet, parsed.packet.srh, 0u) == kS3);
    CHECK(readSegment(packet, parsed.packet.srh, 1u) == kS2);
    CHECK(readBe16(packet.bytes().data() + 4u) == 40u + inner.size());

    const Bytes srh_bytes(packet.bytes().begin() + 40,
                          packet.bytes().begin() + 40 + 40);
    CHECK(!containsBytes(srh_bytes, Bytes(kS1.bytes(), kS1.bytes() + 16)));
    CHECK(containsBytes(srh_bytes, Bytes(kS2.bytes(), kS2.bytes() + 16)));
    CHECK(containsBytes(srh_bytes, Bytes(kS3.bytes(), kS3.bytes() + 16)));

    CHECK(!parse(packet).ok);
}

TEST(h_encaps_red_single_segment_omits_srh) {
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.9.9.9", 64, {7u});
    Packet packet(inner);

    Behavior behavior = Behavior::hEncapsRed({kS1});
    behavior.outer_source = kHeadend;
    Router router;
    addRoute(router, kS1, 128u, kN1, 1u);
    REQUIRE(router.encapsulate(packet, behavior).forwarded());

    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    CHECK(!parsed.packet.has_srh);
    CHECK(parsed.packet.destination == kS1);
    CHECK(parsed.packet.first_next_header == 4u);
    CHECK(parsed.packet.upper_layer_offset == 40u);
    CHECK(parsed.packet.upper_layer_protocol == 4u);
    CHECK(packet.size() == 40u + inner.size());
    CHECK(readBe16(packet.bytes().data() + 4u) == inner.size());
    CHECK(std::equal(inner.begin(), inner.end(), packet.bytes().begin() + 40));
}

TEST(h_encaps_red_preserves_inner_ipv6) {
    const Bytes inner = th::ipv6Packet("2001:db8:aaaa::1", "2001:db8:bbbb::2", 55, {1u, 2u});
    Packet packet(inner);

    Behavior behavior = Behavior::hEncapsRed({kS1, kS2});
    Router router;
    REQUIRE(router.encapsulate(packet, behavior).forwarded());

    ParseOptions options;
    options.srh_mode = SrhValidationMode::AllowReducedFirstHop;
    const ParseResult parsed = parse(packet, options);
    REQUIRE(parsed.ok);
    CHECK(parsed.packet.has_srh);
    CHECK(parsed.packet.destination == kS1);
    CHECK(parsed.packet.srh.segments_left == 1u);
    CHECK(parsed.packet.srh.last_entry == 0u);
    CHECK(parsed.packet.srh.next_header == 41u);
    CHECK(parsed.packet.upper_layer_protocol == 41u);
    CHECK(readSegment(packet, parsed.packet.srh, 0u) == kS2);
    CHECK(std::equal(inner.begin(), inner.end(),
                     packet.bytes().begin() + 40 + parsed.packet.srh.total_length));
}

TEST(h_encaps_red_two_segments_end_to_end) {
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.9.9.9", 64, {0x01u});
    Packet packet(inner);

    Router headend;
    Behavior behavior = Behavior::hEncapsRed({kS1, kS2});
    behavior.outer_source = kHeadend;
    addRoute(headend, kS1, 128u, kN1, 1u);
    REQUIRE(headend.encapsulate(packet, behavior).forwarded());

    ParseOptions options;
    options.srh_mode = SrhValidationMode::AllowReducedFirstHop;
    ParseResult parsed = parse(packet, options);
    REQUIRE(parsed.ok);
    CHECK(parsed.packet.srh.last_entry == 0u);
    CHECK(parsed.packet.srh.segments_left == 1u);
    CHECK(readSegment(packet, parsed.packet.srh, 0u) == kS2);

    Router node1;
    REQUIRE(node1.sidTable().add(kS1, 128u, Behavior::end()));
    addRoute(node1, kS2, 128u, kN2, 2u);
    REQUIRE(node1.process(packet).forwarded());
    parsed = parse(packet);
    REQUIRE(parsed.ok);
    CHECK(parsed.packet.destination == kS2);
    CHECK(parsed.packet.srh.segments_left == 0u);
    CHECK(parsed.packet.srh.last_entry == 0u);
}

TEST(h_encaps_red_single_segment_end_delivers) {
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.9.9.9", 64);
    Packet packet(inner);

    Router headend;
    REQUIRE(headend.encapsulate(packet, Behavior::hEncapsRed({kS1})).forwarded());

    Router node1;
    REQUIRE(node1.sidTable().add(kS1, 128u, Behavior::end()));
    const Outcome outcome = node1.process(packet);
    REQUIRE(outcome.delivered());
    CHECK(outcome.upper_layer_protocol == 4u);
}

TEST(h_encaps_red_multi_hop_end_to_end) {
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.9.9.9", 64, {0x55u, 0x66u, 0x77u});
    const std::size_t inner_size = inner.size();
    Packet packet(inner);

    Router headend;
    Behavior behavior = Behavior::hEncapsRed({kS1, kS2, kS3});
    behavior.outer_source = kHeadend;
    addRoute(headend, kS1, 128u, kN1, 1u);
    const Outcome ingress = headend.encapsulate(packet, behavior);
    REQUIRE(ingress.forwarded());
    CHECK(ingress.next_hop == kN1);

    Router node1;
    REQUIRE(node1.sidTable().add(kS1, 128u, Behavior::end()));
    addRoute(node1, kS2, 128u, kN2, 2u);
    const Outcome hop1 = node1.process(packet);
    REQUIRE(hop1.forwarded());
    CHECK(hop1.next_hop == kN2);
    ParseOptions options;
    options.srh_mode = SrhValidationMode::AllowReducedFirstHop;
    ParseResult parsed = parse(packet, options);
    REQUIRE(parsed.ok);
    CHECK(parsed.packet.destination == kS2);
    CHECK(parsed.packet.srh.segments_left == 1u);

    Router node2;
    REQUIRE(node2.sidTable().add(kS2, 128u, Behavior::end()));
    addRoute(node2, kS3, 128u, kN3, 3u);
    const Outcome hop2 = node2.process(packet);
    REQUIRE(hop2.forwarded());
    CHECK(hop2.next_hop == kN3);
    parsed = parse(packet, options);
    REQUIRE(parsed.ok);
    CHECK(parsed.packet.destination == kS3);
    CHECK(parsed.packet.srh.segments_left == 0u);

    Router node3;
    REQUIRE(node3.sidTable().add(kS3, 128u, Behavior::endDt4(10u)));
    Ipv4Route route;
    route.next_hop = th::v4("192.0.2.9");
    route.interface_id = 4u;
    REQUIRE(node3.vrfTable().getOrCreate(10u).ipv4.insert(
        th::v4("10.0.0.0").data, 8u, route));
    const Outcome egress = node3.process(packet);
    REQUIRE(egress.forwarded());
    CHECK(egress.next_hop_is_ipv4);
    CHECK(egress.next_hop4 == th::v4("192.0.2.9"));
    CHECK(packet.size() == inner_size);
    CHECK(packet.bytes()[8] == 63u);
    const Bytes expected =
        th::ipv4Packet("198.51.100.1", "10.9.9.9", 63u, {0x55u, 0x66u, 0x77u});
    CHECK(std::equal(expected.begin(), expected.end(), packet.bytes().begin()));
}

TEST(h_encaps_red_psp_then_dt4_end_to_end) {
    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.8.8.8", 64, {0xcau, 0xfeu});
    const std::size_t inner_size = inner.size();
    Packet packet(inner);

    Router headend;
    Behavior policy = Behavior::hEncapsRed({kS1, kS2, kS3});
    policy.outer_source = kHeadend;
    addRoute(headend, kS1, 128u, kN1, 1u);
    REQUIRE(headend.encapsulate(packet, policy).forwarded());

    Router node1;
    REQUIRE(node1.sidTable().add(kS1, 128u, Behavior::end()));
    addRoute(node1, kS2, 128u, kN2, 2u);
    REQUIRE(node1.process(packet).forwarded());

    Router node2;
    REQUIRE(node2.sidTable().add(kS2, 128u, Behavior::endX(kN3, 7u, true)));
    const std::size_t with_srh_size = packet.size();
    const Outcome popped = node2.process(packet);
    REQUIRE(popped.forwarded());
    CHECK(popped.next_hop == kN3);
    CHECK(popped.out_interface == 7u);
    CHECK(packet.size() < with_srh_size);

    const ParseResult after_pop = parse(packet);
    REQUIRE(after_pop.ok);
    CHECK(!after_pop.packet.has_srh);
    CHECK(after_pop.packet.first_next_header == 4u);
    CHECK(after_pop.packet.destination == kS3);
    CHECK(after_pop.packet.upper_layer_offset == 40u);
    CHECK(packet.size() == 40u + inner_size);

    Router node3;
    REQUIRE(node3.sidTable().add(kS3, 128u, Behavior::endDt4(20u)));
    Ipv4Route route;
    route.next_hop = th::v4("192.0.2.88");
    route.interface_id = 5u;
    REQUIRE(node3.vrfTable().getOrCreate(20u).ipv4.insert(
        th::v4("10.0.0.0").data, 8u, route));

    const Outcome decapsulated = node3.process(packet);
    REQUIRE(decapsulated.forwarded());
    CHECK(decapsulated.next_hop4 == th::v4("192.0.2.88"));
    CHECK(packet.size() == inner_size);
    CHECK(packet.bytes()[8] == 63u);
}

TEST(encapsulation_rejects_bad_input) {
    Router router;
    Packet empty;
    CHECK(router.encapsulate(empty, Behavior::hEncapsRed({kS1})).dropped());

    Bytes bogus(20u, 0u);
    bogus[0] = 0x00u;
    Packet bad(bogus);
    CHECK(router.encapsulate(bad, Behavior::hEncapsRed({kS1})).dropped());

    const Bytes inner = th::ipv4Packet("198.51.100.1", "10.9.9.9", 64);
    Packet good(inner);
    const Outcome no_path = router.encapsulate(good, Behavior::hEncapsRed({}));
    REQUIRE(no_path.dropped());
    CHECK(no_path.error == ErrorCode::InvalidArgument);

    Packet good2(inner);
    const Outcome wrong_kind = router.encapsulate(good2, Behavior::end());
    REQUIRE(wrong_kind.dropped());
    CHECK(wrong_kind.error == ErrorCode::InvalidBehavior);
}
