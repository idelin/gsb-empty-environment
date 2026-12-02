#include "fixtures.hpp"

using namespace pivguard;
using namespace pivtest;

PIV_TEST(ber_valid_single_byte_tlv_roundtrip) {
    const Bytes value = bytesFromHex("DEADBEEF00112233");
    const Bytes encoded = BerTlvNode::encodeTlv(0x30, value);
    CHECK_EQ(toHex(encoded), std::string("3008DEADBEEF00112233"));

    BerTlvNode node;
    CHECK_OK(BerTlvNode::parse(encoded, node));
    CHECK_EQ(node.tag, 0x30u);
    CHECK_EQ(node.tagBytes.size(), 1u);
    // Tag 0x30 = 0011 0000 carries the BER constructed bit (0x20); the
    // framing decoder reports the wire bit faithfully. PIV treats the 0x30
    // value as an opaque 25-byte FASC-N and parses the 53 container as a flat
    // TLV sequence (see test_fascn_chuid.cpp), rather than recursing here.
    CHECK(node.constructed);
    CHECK_EQ(node.value, value);
    CHECK_EQ(node.headerLength, 2u);

    // A genuinely primitive context tag round-trips with constructed=false.
    const Bytes primitive = bytesFromHex("8103AABBCC");
    BerTlvNode primitiveNode;
    CHECK_OK(BerTlvNode::parse(primitive, primitiveNode));
    CHECK_EQ(primitiveNode.tag, 0x81u);
    CHECK(!primitiveNode.constructed);
    CHECK_EQ(primitiveNode.value, (Bytes{0xAA, 0xBB, 0xCC}));
}

PIV_TEST(ber_sequence_requires_full_consumption) {
    const Bytes sequence = bytesFromHex("3001AA34020102");
    std::vector<BerTlvNode> nodes;
    CHECK_OK(BerTlvNode::parseSequence(sequence, nodes));
    CHECK_EQ(nodes.size(), 2u);
    CHECK_EQ(nodes[0].tag, 0x30u);
    CHECK_EQ(nodes[0].value, Bytes{0xAA});
    CHECK_EQ(nodes[1].tag, 0x34u);
    CHECK_EQ(nodes[1].value, (Bytes{0x01, 0x02}));

    BerTlvNode root;
    CHECK_CODE(BerTlvNode::parse(sequence, root), ErrorCode::BerTrailingBytes);
}

PIV_TEST(ber_multi_byte_tag_valid) {
    // High-tag form for tag number 128: 1F 81 00, followed by length 03.
    const Bytes wire = bytesFromHex("1F810003010203");
    BerTlvNode node;
    CHECK_OK(BerTlvNode::parse(wire, node));
    CHECK_EQ(node.tag, 0x1F8100u);
    CHECK_EQ(node.tagNumber(), 128u);
    CHECK_EQ(node.value, (Bytes{0x01, 0x02, 0x03}));
}

PIV_TEST(ber_multi_byte_tag_redundant_leading_zero_rejected) {
    // 1F 80 1F encodes tag number 31 with a redundant zero base-128 group.
    const Bytes wire = bytesFromHex("1F801F0100");
    BerTlvNode node;
    CHECK_CODE(BerTlvNode::parse(wire, node), ErrorCode::BerInvalidTag);

    // 1F 00 is also a non-minimal/illegal high-tag encoding.
    const Bytes wire2 = bytesFromHex("1F000100");
    CHECK_CODE(BerTlvNode::parse(wire2, node), ErrorCode::BerInvalidTag);
}

PIV_TEST(ber_multi_byte_tag_truncated_rejected) {
    const Bytes wire = bytesFromHex("1F81");  // continuation promised, no final octet
    BerTlvNode node;
    CHECK_CODE(BerTlvNode::parse(wire, node), ErrorCode::BerTruncated);
}

PIV_TEST(ber_indefinite_length_rejected) {
    const Bytes wire = bytesFromHex("7C80010203");
    BerTlvNode node;
    CHECK_CODE(BerTlvNode::parse(wire, node), ErrorCode::BerIndefiniteLength);
}

PIV_TEST(ber_non_minimal_length_8105_injection_rejected) {
    // Malicious injection: tag 0x81 with length bytes "81 05" which claims
    // length 5 in long form although the short form 05 is mandatory.
    const Bytes wire = bytesFromHex("8181050102030405");
    BerTlvNode node;
    VerifyResult result = BerTlvNode::parse(wire, node);
    CHECK_CODE(result, ErrorCode::BerNonMinimalLength);
    CHECK(result.reason.find("shortest") != std::string::npos ||
          result.reason.find("minimal") != std::string::npos);
}

PIV_TEST(ber_non_minimal_long_length_leading_zero_rejected) {
    // 82 00 10 encodes 16 with a redundant leading zero length octet.
    const Bytes wire = bytesFromHex("348200100102030405060708090A0B0C0D0E0F10");
    BerTlvNode node;
    CHECK_CODE(BerTlvNode::parse(wire, node), ErrorCode::BerNonMinimalLength);
}

PIV_TEST(ber_truncated_value_rejected) {
    const Bytes wire = bytesFromHex("30050102");  // declares 5, only 2 present
    BerTlvNode node;
    CHECK_CODE(BerTlvNode::parse(wire, node), ErrorCode::BerTruncated);
}

PIV_TEST(ber_trailing_dirty_bytes_rejected) {
    const Bytes wire = bytesFromHex("3001AA00");  // valid TLV plus dirty byte
    BerTlvNode node;
    CHECK_CODE(BerTlvNode::parse(wire, node), ErrorCode::BerTrailingBytes);
}

PIV_TEST(ber_container_trailing_bytes_rejected) {
    // 7C container value holds a complete 82 TLV (82 01 01) plus one dirty
    // byte 0x99; the outer length 04 covers all four content bytes.
    const Bytes wire = bytesFromHex("7C0482010199");
    BerTlvNode node;
    CHECK_OK(BerTlvNode::parse(wire, node));  // outer frame is well formed
    std::vector<BerTlvNode> children;
    VerifyResult result = node.parseChildrenAsSequence(children);
    CHECK(!result.ok());
    CHECK(result.code == ErrorCode::BerTruncated ||
          result.code == ErrorCode::BerTrailingBytes);
}

PIV_TEST(ber_long_form_length_roundtrip_for_large_value) {
    const Bytes value(200, 0x5A);
    const Bytes encoded = BerTlvNode::encodeTlv(0x3E, value);
    CHECK_EQ(encoded[0], 0x3E);
    CHECK_EQ(encoded[1], 0x81);  // minimal long form, one length octet
    CHECK_EQ(encoded[2], 200);
    BerTlvNode node;
    CHECK_OK(BerTlvNode::parse(encoded, node));
    CHECK_EQ(node.value.size(), 200u);
}

PIV_TEST(ber_encode_length_is_shortest_form) {
    CHECK_EQ(BerTlvNode::encodeLength(5), Bytes{0x05});
    CHECK_EQ(BerTlvNode::encodeLength(127), Bytes{0x7F});
    CHECK_EQ(BerTlvNode::encodeLength(128), (Bytes{0x81, 0x80}));
    CHECK_EQ(BerTlvNode::encodeLength(255), (Bytes{0x81, 0xFF}));
    CHECK_EQ(BerTlvNode::encodeLength(256), (Bytes{0x82, 0x01, 0x00}));
    CHECK_EQ(BerTlvNode::encodeLength(65535), (Bytes{0x82, 0xFF, 0xFF}));
}

PIV_TEST(ber_duplicate_critical_child_detected) {
    Bytes body = BerTlvNode::encodeTlv(0x81, Bytes{0x01}) +
                 BerTlvNode::encodeTlv(0x81, Bytes{0x02});
    const Bytes container = BerTlvNode::encodeTlv(0x7C, body);
    BerTlvNode node;
    CHECK_OK(BerTlvNode::parseTree(container, node));  // generic tree keeps both
    CHECK_EQ(node.children.size(), 2u);
    CHECK_CODE(node.requireUniqueCriticalTags({0x80, 0x81, 0x82}),
              ErrorCode::BerDuplicateTag);
}

PIV_TEST(ber_find_helpers) {
    const Bytes wire = bytesFromHex("7C06800111820122");
    BerTlvNode node;
    CHECK_OK(BerTlvNode::parseTree(wire, node));
    CHECK(node.find(0x80) != nullptr);
    CHECK(node.find(0x81) == nullptr);
    CHECK_EQ(*node.childValue(0x82), Bytes{0x22});
    CHECK_EQ(node.findAll(0x80).size(), 1u);
    CHECK(node.contains(0x7C) == false);  // children only, not self
}
