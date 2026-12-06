#include "test_framework.hpp"
#include "test_helpers.hpp"

#include "shim6/codec.hpp"

using namespace shim6;
using namespace shim6test;

SHIM_TEST(ipv6_address_parse_and_format) {
    auto address = Ipv6Address::parse("2001:db8:0:0:0:0:0:1");
    SHIM_CHECK(address.has_value());
    SHIM_CHECK_EQ(address->toString(), "2001:db8::1");

    auto loopback = Ipv6Address::parse("::1");
    SHIM_CHECK(loopback.has_value());
    SHIM_CHECK(loopback->isLoopback());
    SHIM_CHECK_EQ(loopback->toString(), "::1");

    SHIM_CHECK(!Ipv6Address::parse("2001:db8:::1").has_value());
    SHIM_CHECK(!Ipv6Address::parse("not-an-ipv6").has_value());
}

SHIM_TEST(control_message_roundtrip_and_checksum) {
    ShimMessage message;
    message.type = MessageType::I1;
    message.context_tag = 0x0123456789abcULL;
    message.initiator_nonce = 0xaabbccddU;

    UlidPair pair{kAliceUlid, kBobUlid};
    message.options.push_back(
        Option{static_cast<std::uint8_t>(OptionType::UlidPair), encodeUlidPairData(pair)});

    LocatorListOption list{42U, {kAliceLocator1, kAliceLocator2}};
    message.options.push_back(
        Option{static_cast<std::uint8_t>(OptionType::LocatorList),
               encodeLocatorListData(list)});
    message.options.push_back(
        Option{static_cast<std::uint8_t>(OptionType::ResponderValidator), Bytes(101, 0x5a)});

    Result<Bytes> encoded = encodeMessage(message);
    SHIM_CHECK_OK(encoded);
    Bytes wire = encoded.take();
    SHIM_CHECK_EQ(wire.size() % 8U, 0U);
    SHIM_CHECK_EQ(wire[1], static_cast<std::uint8_t>(wire.size() / 8U - 1U));

    Result<ShimMessage> decoded = decodeMessage(wire);
    SHIM_CHECK_OK(decoded);
    ShimMessage parsed = decoded.take();
    SHIM_CHECK_EQ(parsed.type, MessageType::I1);
    SHIM_CHECK_EQ(parsed.context_tag, message.context_tag);
    SHIM_CHECK_EQ(parsed.initiator_nonce, message.initiator_nonce);
    SHIM_CHECK(parsed.has_ulid_pair);
    SHIM_CHECK_EQ(parsed.ulid_pair, pair);
    SHIM_CHECK(parsed.has_locator_list);
    SHIM_CHECK_EQ(parsed.locator_list, list);
    SHIM_CHECK_EQ(parsed.options.size(), 3U);

    Bytes tampered_checksum = wire;
    tampered_checksum[20] ^= 0x01U;
    SHIM_CHECK_ERROR(decodeMessage(tampered_checksum), ProtocolError::BadChecksum);

    Bytes tampered_checksum_field = wire;
    tampered_checksum_field[4] ^= 0xffU;
    SHIM_CHECK_ERROR(decodeMessage(tampered_checksum_field), ProtocolError::BadChecksum);

    Bytes truncated = wire;
    truncated.pop_back();
    SHIM_CHECK_ERROR(decodeMessage(truncated), ProtocolError::InvalidHeaderLength);
}

SHIM_TEST(rejects_context_tag_overflow) {
    ShimMessage message;
    message.type = MessageType::I1;
    message.context_tag = kMaxContextTag + 1ULL;
    SHIM_CHECK_ERROR(encodeMessage(message), ProtocolError::BadContextTag);
}

SHIM_TEST(rejects_non_canonical_locator_and_option_length) {
    Bytes bad_locator_data;
    appendBe32(bad_locator_data, 1U);
    bad_locator_data.push_back(2);
    bad_locator_data.push_back(16);
    appendBe16(bad_locator_data, 0);
    appendRaw(bad_locator_data, kAliceLocator1.bytes.data(), 16);

    ShimMessage message;
    message.type = MessageType::I2;
    message.context_tag = 0x123456789ULL;
    message.initiator_nonce = 1U;
    message.responder_nonce = 2U;
    message.options.push_back(
        Option{static_cast<std::uint8_t>(OptionType::LocatorList), bad_locator_data});

    Result<Bytes> encoded = encodeMessage(message);
    SHIM_CHECK_OK(encoded);
    SHIM_CHECK_ERROR(decodeMessage(encoded.value()), ProtocolError::NonCanonicalOptionLength);

    Bytes malformed_option_block = {2, 20, 0, 0, 0, 0};
    Result<std::vector<Option>> options =
        parseOptionBlock(malformed_option_block.data(), malformed_option_block.size());
    SHIM_CHECK_ERROR(options, ProtocolError::NonCanonicalOptionLength);
}

SHIM_TEST(payload_header_uses_47_bit_tag_and_p_bit) {
    std::uint64_t tag = kMaxContextTag;
    Result<Bytes> encoded = encodePayloadHeader(tag);
    SHIM_CHECK_OK(encoded);
    Bytes wire = encoded.take();
    SHIM_CHECK_EQ(wire.size(), 8U);
    SHIM_CHECK((wire[2] & 0x80U) != 0);

    Result<std::uint64_t> decoded = decodePayloadHeader(wire);
    SHIM_CHECK_OK(decoded);
    SHIM_CHECK_EQ(decoded.value(), tag);

    Bytes bad = wire;
    bad[1] = 1;
    SHIM_CHECK_ERROR(decodePayloadHeader(bad), ProtocolError::InvalidHeaderLength);
}
