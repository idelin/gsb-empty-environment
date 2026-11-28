#include "test_framework.hpp"
#include "test_helpers.hpp"

#include <cstddef>
#include <cstdint>
#include <vector>

using namespace srv6;

namespace {

const Ipv6Address kSource = th::v6("2001:db8:ffff::1");
const Ipv6Address kS1 = th::v6("2001:db8:1::1");
const Ipv6Address kS2 = th::v6("2001:db8:2::1");
const Ipv6Address kS3 = th::v6("2001:db8:3::1");

Bytes pad1() {
    return Bytes{0u};
}

Bytes padN(std::size_t total) {
    Bytes out;
    out.push_back(4u);
    out.push_back(static_cast<std::uint8_t>(total - 2u));
    out.resize(total, 0u);
    return out;
}

Bytes hmacTlv(std::size_t value_length = 40u) {
    Bytes out;
    out.push_back(5u);
    out.push_back(static_cast<std::uint8_t>(value_length));
    out.resize(2u + value_length, 0u);
    return out;
}

Bytes append(const Bytes& a, const Bytes& b) {
    Bytes out = a;
    out.insert(out.end(), b.begin(), b.end());
    return out;
}

}  // namespace

TEST(parse_reduced_srh_strict_rejects) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64, {1u, 2u, 3u});
    const Bytes srh = th::srh({kS3, kS2}, 4u, 2u);
    const Bytes packet_bytes = th::outerWithSrh(srh, inner, "2001:db8:ffff::1",
                                                "2001:db8:1::1");
    const Packet packet(packet_bytes);

    const ParseResult strict = parse(packet);
    CHECK(!strict.ok);
    CHECK(strict.error == ErrorCode::SegmentsLeftExceedsLastEntry);

    ParseOptions options;
    options.srh_mode = SrhValidationMode::AllowReducedFirstHop;
    const ParseResult reduced = parse(packet, options);
    REQUIRE(reduced.ok);
    REQUIRE(reduced.packet.has_srh);
    CHECK(reduced.packet.srh.reduced_first_hop);
    CHECK(reduced.packet.srh.segments_left == 2u);
    CHECK(reduced.packet.srh.last_entry == 1u);
    CHECK(reduced.packet.srh.total_length == 40u);
    CHECK(reduced.packet.srh.tlv_length == 0u);
    CHECK(reduced.packet.destination == kS1);
    CHECK(reduced.packet.upper_layer_offset == 80u);
    CHECK(reduced.packet.upper_layer_protocol == 4u);
    CHECK(reduced.packet.ext_headers.size() == 1u);
    CHECK(reduced.packet.ext_headers[0].is_srh);
    CHECK(reduced.packet.ext_headers[0].prev_next_header_offset == 6u);
    CHECK(readSegment(packet, reduced.packet.srh, 0u) == kS3);
    CHECK(readSegment(packet, reduced.packet.srh, 1u) == kS2);
}

TEST(parse_full_srh_strict_ok) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);
    const Bytes srh = th::srh({kS3, kS2, kS1}, 4u, 2u, 0x1234u);
    const Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1"));

    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    CHECK(parsed.packet.has_srh);
    CHECK(!parsed.packet.srh.reduced_first_hop);
    CHECK(parsed.packet.srh.segments_left == 2u);
    CHECK(parsed.packet.srh.last_entry == 2u);
    CHECK(parsed.packet.srh.tag == 0x1234u);
    CHECK(readSegment(packet, parsed.packet.srh, 0u) == kS3);
    CHECK(readSegment(packet, parsed.packet.srh, 1u) == kS2);
    CHECK(readSegment(packet, parsed.packet.srh, 2u) == kS1);
}

TEST(parse_rejects_segments_left_beyond_reduced_slot) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);

    const Bytes one = th::srh({kS2}, 4u, 2u);  // Last Entry 0, SL 2
    const Packet p1(th::outerWithSrh(one, inner, "2001:db8:ffff::1", "2001:db8:1::1"));
    ParseOptions options;
    options.srh_mode = SrhValidationMode::AllowReducedFirstHop;
    CHECK(!parse(p1, options).ok);

    const Bytes two = th::srh({kS3, kS2}, 4u, 3u);  // Last Entry 1, SL 3
    const Packet p2(th::outerWithSrh(two, inner, "2001:db8:ffff::1", "2001:db8:1::1"));
    CHECK(!parse(p2, options).ok);
}

TEST(parse_rejects_short_hdr_ext_len_for_last_entry) {
    Bytes routing(8u, 0u);
    routing[0] = 4u;   // Next Header
    routing[1] = 0u;   // Hdr Ext Len -> 8 bytes
    routing[2] = 4u;   // Routing Type
    routing[3] = 0u;   // Segments Left
    routing[4] = 2u;   // Last Entry = 2 -> needs 56 bytes
    Bytes body = routing;
    body.push_back(0u);
    const Bytes packet_bytes =
        buildIpv6Packet(43u, 64u, kSource, kS1, body);
    const ParseResult parsed = parse(Packet(packet_bytes));
    CHECK(!parsed.ok);
    CHECK(parsed.error == ErrorCode::SrhSegmentListTruncated);
}

TEST(parse_rejects_truncated_payload) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);
    const Bytes srh = th::srh({kS2}, 4u, 0u);
    Bytes packet_bytes = th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1");
    REQUIRE(packet_bytes.size() > 41u);
    packet_bytes.pop_back();
    const ParseResult parsed = parse(Packet(packet_bytes));
    CHECK(!parsed.ok);
    CHECK(parsed.error == ErrorCode::PayloadLengthTruncated);
}

TEST(parse_rejects_non_ipv6) {
    Bytes packet_bytes(40u, 0u);
    packet_bytes[0] = 0x45u;
    const ParseResult parsed = parse(Packet(packet_bytes));
    CHECK(!parsed.ok);
    CHECK(parsed.error == ErrorCode::BadIpv6Version);
}

TEST(parse_non_srh_routing_type) {
    Bytes routing(8u, 0u);
    routing[0] = 4u;  // Next Header
    routing[1] = 0u;  // Hdr Ext Len
    routing[2] = 3u;  // Routing Type (not SRH)
    routing[3] = 1u;  // Segments Left
    const Bytes bad = buildIpv6Packet(43u, 64u, kSource, kS1, routing);
    const ParseResult parsed = parse(Packet(bad));
    CHECK(!parsed.ok);
    CHECK(parsed.error == ErrorCode::UnsupportedRoutingType);

    routing[3] = 0u;
    const Bytes good = buildIpv6Packet(43u, 64u, kSource, kS1, routing);
    const ParseResult parsed_good = parse(Packet(good));
    CHECK(parsed_good.ok);
    CHECK(!parsed_good.packet.has_srh);
}

TEST(parse_srh_tlvs_and_alignment) {
    Bytes tlvs = pad1();
    tlvs = append(tlvs, padN(7u));
    tlvs = append(tlvs, hmacTlv(40u));
    tlvs = append(tlvs, padN(6u));

    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);
    const Bytes srh = th::srh({kS2}, 4u, 0u, 0u, tlvs);
    const Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1"));

    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    REQUIRE(parsed.packet.tlvs.size() == 4u);
    CHECK(parsed.packet.tlvs[0].type == 0u);
    CHECK(parsed.packet.tlvs[0].total_length == 1u);
    CHECK(parsed.packet.tlvs[1].type == 4u);
    CHECK(parsed.packet.tlvs[1].total_length == 7u);
    CHECK(parsed.packet.tlvs[2].type == 5u);
    CHECK(parsed.packet.tlvs[2].length == 40u);
    CHECK(parsed.packet.tlvs[2].aligned);
    CHECK(parsed.packet.tlvs[3].type == 4u);

    const Bytes misaligned_tlvs = append(pad1(), hmacTlv(40u));
    const Bytes bad_srh = th::srh({kS2}, 4u, 0u, 0u, misaligned_tlvs);
    const Packet bad_packet(
        th::outerWithSrh(bad_srh, inner, "2001:db8:ffff::1", "2001:db8:1::1"));
    const ParseResult bad = parse(bad_packet);
    CHECK(!bad.ok);
    CHECK(bad.error == ErrorCode::TlvAlignmentError);

    ParseOptions lenient;
    lenient.enforce_tlv_alignment = false;
    CHECK(parse(bad_packet, lenient).ok);
}

TEST(parse_rejects_malformed_tlv) {
    const Bytes tlvs{5u, 200u};
    const Bytes srh = th::srh({kS2}, 4u, 0u, 0u, tlvs);
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);
    const Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1"));
    const ParseResult parsed = parse(packet);
    CHECK(!parsed.ok);
    CHECK(parsed.error == ErrorCode::MalformedSrhTlv);
}

TEST(extension_chain_before_and_after_srh) {
    Bytes hop_by_hop(8u, 0u);
    hop_by_hop[0] = 43u;
    hop_by_hop[1] = 0u;

    const Bytes srh = th::srh({kS2}, 60u, 0u);

    Bytes destination_options(8u, 0u);
    destination_options[0] = 59u;
    destination_options[1] = 0u;

    const Bytes payload{0xdeu, 0xadu, 0xbeu, 0xefu};
    Bytes body = hop_by_hop;
    body.insert(body.end(), srh.begin(), srh.end());
    body.insert(body.end(), destination_options.begin(), destination_options.end());
    body.insert(body.end(), payload.begin(), payload.end());

    const Bytes packet_bytes = buildIpv6Packet(0u, 64u, kSource, kS1, body);
    const Packet packet(packet_bytes);
    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    REQUIRE(parsed.packet.ext_headers.size() == 3u);
    CHECK(parsed.packet.ext_headers[0].protocol == 0u);
    CHECK(parsed.packet.ext_headers[1].protocol == 43u);
    CHECK(parsed.packet.ext_headers[1].is_srh);
    CHECK(parsed.packet.ext_headers[2].protocol == 60u);
    CHECK(parsed.packet.srh.prev_next_header_offset == 40u);
    CHECK(parsed.packet.srh.next_header == 60u);
    CHECK(parsed.packet.upper_layer_offset == 40u + 8u + 24u + 8u);
    CHECK(parsed.packet.upper_layer_protocol == 59u);
}

TEST(strip_srh_rewrites_predecessor_next_header) {
    Bytes hop_by_hop(8u, 0u);
    hop_by_hop[0] = 43u;
    hop_by_hop[1] = 0u;

    const Bytes srh = th::srh({kS2}, 60u, 0u);
    Bytes destination_options(8u, 0u);
    destination_options[0] = 59u;
    destination_options[1] = 0u;

    Bytes body = hop_by_hop;
    body.insert(body.end(), srh.begin(), srh.end());
    body.insert(body.end(), destination_options.begin(), destination_options.end());
    const Bytes packet_bytes = buildIpv6Packet(0u, 64u, kSource, kS1, body);
    Packet packet(packet_bytes);

    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    const std::size_t old_payload = readBe16(packet.bytes().data() + 4u);
    const std::size_t old_size = packet.size();

    REQUIRE(stripSrh(packet, parsed.packet));
    CHECK(packet.size() == old_size - parsed.packet.srh.total_length);
    CHECK(readBe16(packet.bytes().data() + 4u) ==
          old_payload - parsed.packet.srh.total_length);
    CHECK(packet.bytes()[40u] == 60u);

    const ParseResult again = parse(packet);
    REQUIRE(again.ok);
    REQUIRE(again.packet.ext_headers.size() == 2u);
    CHECK(again.packet.ext_headers[0].protocol == 0u);
    CHECK(again.packet.ext_headers[0].next_header == 60u);
    CHECK(again.packet.ext_headers[1].protocol == 60u);
    CHECK(again.packet.upper_layer_protocol == 59u);
    CHECK(!again.packet.has_srh);
}

TEST(decapsulate_outer_leaves_inner_packet) {
    const Bytes inner =
        th::ipv6Packet("2001:db8:aaaa::1", "2001:db8:bbbb::9", 32, {1u, 2u, 3u, 4u});
    const Bytes srh = th::srh({kS2}, 41u, 0u);
    Packet packet(th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1"));

    const ParseResult parsed = parse(packet);
    REQUIRE(parsed.ok);
    REQUIRE(decapsulateOuter(packet, parsed.packet));
    CHECK(packet.bytes() == inner);
}

TEST(parse_trailing_link_padding_can_be_rejected) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64);
    const Bytes srh = th::srh({kS2}, 4u, 0u);
    Bytes packet_bytes = th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1");
    packet_bytes.push_back(0u);
    packet_bytes.push_back(0u);

    CHECK(parse(Packet(packet_bytes)).ok);
    ParseOptions strict;
    strict.allow_trailing_bytes = false;
    CHECK(!parse(Packet(packet_bytes), strict).ok);
}

TEST(parser_survives_every_truncation) {
    Bytes tlvs = pad1();
    tlvs = append(tlvs, hmacTlv(40u));
    const Bytes srh = th::srh({kS3, kS2, kS1}, 60u, 1u, 0u, tlvs);
    Bytes hop_by_hop(8u, 0u);
    hop_by_hop[0] = 43u;
    Bytes destination_options(8u, 0u);
    destination_options[0] = 59u;

    Bytes body = hop_by_hop;
    body.insert(body.end(), srh.begin(), srh.end());
    body.insert(body.end(), destination_options.begin(), destination_options.end());
    body.insert(body.end(), 32u, 0x5Au);
    const Bytes base = buildIpv6Packet(0u, 64u, kSource, kS3, body);

    ParseOptions reduced;
    reduced.srh_mode = SrhValidationMode::AllowReducedFirstHop;
    for (std::size_t length = 0; length <= base.size(); ++length) {
        const Bytes prefix(base.begin(), base.begin() + static_cast<Bytes::difference_type>(length));
        const Packet packet(prefix);
        (void)parse(packet);
        (void)parse(packet, reduced);
    }
    CHECK(true);
}

TEST(parser_survives_byte_mutations) {
    const Bytes inner = th::ipv4Packet("192.0.2.1", "198.51.100.9", 64, {1u, 2u});
    const Bytes srh = th::srh({kS3, kS2, kS1}, 4u, 2u);
    const Bytes base = th::outerWithSrh(srh, inner, "2001:db8:ffff::1", "2001:db8:1::1");

    std::uint32_t state = 0x12345678u;
    ParseOptions reduced;
    reduced.srh_mode = SrhValidationMode::AllowReducedFirstHop;
    for (int iteration = 0; iteration < 4000; ++iteration) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        Bytes mutated = base;
        const std::size_t position = static_cast<std::size_t>(state) % mutated.size();
        mutated[position] = static_cast<std::uint8_t>(state >> 24);
        const Packet packet(mutated);
        const ParseResult strict = parse(packet);
        const ParseResult relaxed = parse(packet, reduced);
        if (relaxed.ok) {
            const ParsedPacket& parsed = relaxed.packet;
            for (std::uint8_t i = 0; i <= parsed.srh.last_entry && i < 4u; ++i) {
                (void)readSegment(packet, parsed.srh, i);
            }
            Packet copy(mutated);
            (void)stripSrh(copy, parsed);
        }
        (void)strict;
    }
    CHECK(true);
}
