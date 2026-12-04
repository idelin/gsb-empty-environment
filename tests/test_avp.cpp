#include "pana_test.hpp"

#include "pana/avp.hpp"
#include "pana/message.hpp"

using namespace pana;

PANA_TEST(avp_u32_wire_layout) {
    const Avp avp = Avp::u32Value(AVP_CODE_KEY_ID, 0x01020304u);
    const Bytes wire = avp.encode();
    PANA_CHECK_EQ(wire.size(), 12u);
    PANA_CHECK_EQ(readBe32(wire.data() + 0), AVP_CODE_KEY_ID);
    PANA_CHECK_EQ(wire[4], 0x00);  // flags
    PANA_CHECK_EQ(wire[5], 0x00);   // reserved
    PANA_CHECK_EQ(readBe16(wire.data() + 6), 4u);  // Length counts Value only
    PANA_CHECK_EQ(readBe32(wire.data() + 8), 0x01020304u);

    std::size_t consumed = 0;
    const Avp parsed = parseAvp(wire.data(), wire.size(), consumed);
    PANA_CHECK_EQ(consumed, 12u);
    PANA_CHECK_EQ(parsed.code, AVP_CODE_KEY_ID);
    PANA_CHECK_EQ(parsed.asU32(), 0x01020304u);
}

PANA_TEST(avp_short_value_is_zero_padded_to_four) {
    Avp avp = Avp::octetValue(AVP_CODE_NONCE, Bytes{0xAB});
    PANA_CHECK_EQ(avp.wireSize(), 12u);  // 8 header + 1 value + 3 padding
    const Bytes wire = avp.encode();
    PANA_CHECK_EQ(wire.size(), 12u);
    PANA_CHECK_EQ(readBe16(wire.data() + 6), 1u);
    PANA_CHECK_EQ(wire[8], 0xAB);
    PANA_CHECK_EQ(wire[9], 0x00);
    PANA_CHECK_EQ(wire[10], 0x00);
    PANA_CHECK_EQ(wire[11], 0x00);

    const std::vector<Avp> parsed = parseAvpList(wire);
    PANA_CHECK_EQ(parsed.size(), 1u);
    PANA_CHECK_EQ(parsed[0].value.size(), 1u);
    PANA_CHECK_EQ(parsed[0].value[0], 0xAB);
}

PANA_TEST(avp_vendor_flag_carries_vendor_id) {
    const Bytes value = {'v', 'e', 'n', 'd'};
    const Avp avp = Avp::octetValue(0x00000100u, value, true, 0x0000ACEEu);
    PANA_CHECK(avp.vendor());
    PANA_CHECK_EQ(avp.wireSize(), 16u);  // 8 + 4 vendor + 4 value
    const Bytes wire = avp.encode();
    PANA_CHECK_EQ(wire[4], AVP_FLAG_VENDOR);
    PANA_CHECK_EQ(readBe32(wire.data() + 8), 0x0000ACEEu);
    PANA_CHECK_EQ(readBe16(wire.data() + 6), 4u);

    std::size_t consumed = 0;
    const Avp parsed = parseAvp(wire.data(), wire.size(), consumed);
    PANA_CHECK_EQ(consumed, 16u);
    PANA_CHECK(parsed.vendor());
    PANA_CHECK_EQ(parsed.vendorId, 0x0000ACEEu);
    PANA_CHECK(constantTimeEqual(parsed.value, value));
}

PANA_TEST(avp_list_mixed_alignment_roundtrip) {
    PanaMessage message;
    message.type = MessageType::PanaAuthAnswer;
    message.flags = FLAG_S;
    message.sessionId = 7;
    message.sequence = 3;
    message.avps.push_back(Avp::u32Value(AVP_CODE_KEY_ID, 1));
    message.avps.push_back(Avp::octetValue(AVP_CODE_RESULT_CODE, Bytes{0x00}));  // 1 byte
    message.avps.push_back(Avp::octetValue(AVP_CODE_NONCE, Bytes(33, 0x11)));   // 33 -> pad
    message.avps.push_back(Avp::u32Value(AVP_CODE_SESSION_LIFETIME, 3600));

    const Bytes wire = message.encode();
    const PanaMessage decoded = decodeMessage(wire);
    PANA_CHECK_EQ(decoded.avps.size(), 4u);
    PANA_CHECK_EQ(decoded.findAvp(AVP_CODE_KEY_ID)->asU32(), 1u);
    PANA_CHECK_EQ(decoded.findAvp(AVP_CODE_RESULT_CODE)->value.size(), 1u);
    PANA_CHECK_EQ(decoded.findAvp(AVP_CODE_NONCE)->value.size(), 33u);
    PANA_CHECK_EQ(decoded.findAvp(AVP_CODE_SESSION_LIFETIME)->asU32(), 3600u);
}

PANA_TEST(avp_reject_nonzero_padding) {
    // AVP with 1 value byte; craft padding byte at offset 9 as 0x01.
    Bytes wire = Avp::octetValue(AVP_CODE_NONCE, Bytes{0xAB}).encode();
    wire[9] = 0x01;
    PANA_CHECK_THROWS_ERROR(parseAvpList(wire), PanaError::BadAvpPadding);

    // Flip the last padding byte of a 33-byte value AVP: 8 header + 33 value
    // = 41 -> 44 wire bytes with 3 padding bytes at offsets 41..43.
    Bytes wire2 = Avp::octetValue(AVP_CODE_NONCE, Bytes(33, 0x11)).encode();
    PANA_CHECK_EQ(wire2.size(), 44u);
    wire2[43] = 0xFF;
    PANA_CHECK_THROWS_ERROR(parseAvpList(wire2), PanaError::BadAvpPadding);
}

PANA_TEST(avp_reject_length_overrun) {
    Bytes wire = Avp::u32Value(AVP_CODE_KEY_ID, 1).encode();
    putBe16(wire.data() + 6, 100);  // claim 100 value octets
    PANA_CHECK_THROWS_ERROR(parseAvpList(wire), PanaError::BadAvpLength);

    // Region shorter than the base header.
    PANA_CHECK_THROWS_ERROR(parseAvpList(Bytes(5, 0)), PanaError::Truncated);
}

PANA_TEST(avp_reject_nonzero_reserved_byte) {
    Bytes wire = Avp::u32Value(AVP_CODE_KEY_ID, 1).encode();
    wire[5] = 0x01;
    PANA_CHECK_THROWS_ERROR(parseAvpList(wire), PanaError::BadAvpReserved);
}

PANA_TEST(avp_reject_reserved_flag_bits) {
    Bytes wire = Avp::u32Value(AVP_CODE_KEY_ID, 1).encode();
    wire[4] = 0x01;  // reserved AVP flag bit
    PANA_CHECK_THROWS_ERROR(parseAvpList(wire), PanaError::BadVendorFlag);
}

PANA_TEST(avp_vendor_flag_requires_vendor_id) {
    Bytes wire(8, 0x00);
    putBe32(wire.data() + 0, 0x00000100);
    wire[4] = AVP_FLAG_VENDOR;
    wire[5] = 0x00;
    putBe16(wire.data() + 6, 0);
    PANA_CHECK_THROWS_ERROR(parseAvpList(wire), PanaError::BadVendorFlag);
}

PANA_TEST(avp_as_u32_requires_four_bytes) {
    const Avp bad = Avp::octetValue(AVP_CODE_RESULT_CODE, Bytes{0, 1});
    PANA_CHECK_THROWS(bad.asU32(), PanaException);
}

PANA_TEST(avp_encode_rejects_oversized_value) {
    Avp huge = Avp::octetValue(AVP_CODE_NONCE, Bytes(65536, 0x00));
    PANA_CHECK_THROWS_ERROR(huge.encode(), PanaError::EncodingFailure);
}

PANA_TEST(avp_list_rejects_garbage_trailing_bytes) {
    // A valid 12-byte AVP followed by a single non-aligned garbage byte: the
    // list loop tries to parse it as a header and fails/truncates.
    Bytes wire = Avp::u32Value(AVP_CODE_KEY_ID, 1).encode();
    wire.push_back(0x00);
    PANA_CHECK_THROWS(parseAvpList(wire), PanaException);
}
