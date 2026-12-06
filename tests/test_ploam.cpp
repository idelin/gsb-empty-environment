#include "test_framework.hpp"

#include <array>
#include <vector>

#include "gpon/counter.hpp"
#include "gpon/ploam.hpp"

using namespace gponsec;
using namespace gponsec::ploam;

GPON_TEST(ploam_crc8_known_vectors) {
    const uint8_t sample1[12] = {0x01, 0x0c, 0x00, 0x01, 0x12, 0x34,
                                  0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    GPON_CHECK_EQ(crc8(sample1, sizeof(sample1)), 0xb6u);
    const uint8_t sample2[12] = {0x02, 0x0d, 0x01, 0x00, 0x00, 0x00,
                                 0x05, 0x00, 0x00, 0x00, 0x00, 0x00};
    GPON_CHECK_EQ(crc8(sample2, sizeof(sample2)), 0xc4u);
}

GPON_TEST(ploam_encode_decode_roundtrip_and_crc_detects_corruption) {
    Message message = buildKeySwitchingTime(7, 3, 499321133u);
    const auto raw = encode(message);
    GPON_CHECK_EQ(raw.size(), MESSAGE_SIZE);
    GPON_CHECK_EQ(raw[0], 7u);
    GPON_CHECK_EQ(raw[1], TYPE_DOWNSTREAM_KEY_SWITCHING_TIME);

    const DecodeResult decoded = decode(raw);
    GPON_CHECK_TRUE(decoded.wellFormed);
    GPON_CHECK_TRUE(decoded.crcValid);
    GPON_CHECK_EQ(decoded.message.onuId, 7u);
    GPON_CHECK_EQ(decoded.message.type, TYPE_DOWNSTREAM_KEY_SWITCHING_TIME);

    uint8_t index = 0;
    uint32_t target = 0;
    GPON_CHECK_TRUE(parseKeySwitchingTime(decoded.message, index, target));
    GPON_CHECK_EQ(index, 3u);
    GPON_CHECK_EQ(target, 499321133u);

    // Corrupt one content byte -> CRC must fail.
    auto corrupted = raw;
    corrupted[5] ^= 0xFF;
    const DecodeResult bad = decode(corrupted);
    GPON_CHECK_TRUE(bad.wellFormed);
    GPON_CHECK_FALSE(bad.crcValid);

    // Truncated input is rejected as malformed.
    GPON_CHECK_FALSE(decode(raw.data(), 12).wellFormed);
    GPON_CHECK_FALSE(decode(nullptr, 13).wellFormed);
}

GPON_TEST(key_fragment_split_assemble_and_parse) {
    Key128 key{};
    for (size_t i = 0; i < key.size(); ++i) key[i] = static_cast<uint8_t>(0x40 + i);

    std::array<uint8_t, 8> first{};
    std::array<uint8_t, 8> second{};
    splitKey(key, first, second);
    GPON_CHECK_EQ(first[0], key[0]);
    GPON_CHECK_EQ(first[7], key[7]);
    GPON_CHECK_EQ(second[0], key[8]);
    GPON_CHECK_EQ(second[7], key[15]);

    const Message fragmentMessage =
        buildEncryptionKeyFragment(1, 0, KEY_FRAGMENT_SECOND, second);
    GPON_CHECK_EQ(fragmentMessage.type, TYPE_UPSTREAM_ENCRYPTION_KEY);
    const auto raw = encode(fragmentMessage);
    const DecodeResult decoded = decode(raw);
    GPON_CHECK_TRUE(decoded.crcValid);

    KeyFragment parsed;
    GPON_CHECK_TRUE(parseEncryptionKeyFragment(decoded.message, parsed));
    GPON_CHECK_EQ(parsed.keyIndex, 0u);
    GPON_CHECK_EQ(parsed.fragmentIndex, KEY_FRAGMENT_SECOND);
    GPON_CHECK(std::equal(parsed.piece.begin(), parsed.piece.end(), second.begin()));

    const Key128 reassembled = assembleKey(first, parsed.piece);
    GPON_CHECK_TRUE(constantTimeEqual(reassembled, key));
}

GPON_TEST(switch_time_masks_to_30_bits) {
    const Message message = buildKeySwitchingTime(0xFF, 1, 0xFFFFFFFFu);
    uint8_t index = 99;
    uint32_t target = 0;
    GPON_CHECK_TRUE(parseKeySwitchingTime(message, index, target));
    GPON_CHECK_EQ(index, 1u);
    GPON_CHECK_EQ(target, GPON_SFC_MASK);
    GPON_CHECK_EQ(message.onuId, BROADCAST_ONU_ID);
}

GPON_TEST(encrypted_port_id_list_codec) {
    std::vector<std::pair<uint16_t, bool>> ports = {
        {0x010, true}, {0x020, false}, {0x3FF, true}};
    const Message message = buildEncryptedPortId(1, ports);
    const auto raw = encode(message);
    const DecodeResult decoded = decode(raw);
    GPON_CHECK_TRUE(decoded.crcValid);

    std::vector<std::pair<uint16_t, bool>> parsed;
    GPON_CHECK_TRUE(parseEncryptedPortId(decoded.message, parsed));
    GPON_CHECK_EQ(parsed.size(), 3u);
    GPON_CHECK_EQ(parsed[0].first, 0x010u);
    GPON_CHECK_TRUE(parsed[0].second);
    GPON_CHECK_EQ(parsed[1].first, 0x020u);
    GPON_CHECK_FALSE(parsed[1].second);
    GPON_CHECK_EQ(parsed[2].first, 0x3FFu);
    GPON_CHECK_TRUE(parsed[2].second);
}

GPON_TEST(acknowledge_codec) {
    const Message ack = buildAcknowledge(5, TYPE_DOWNSTREAM_KEY_SWITCHING_TIME, 2);
    const auto raw = encode(ack);
    const DecodeResult decoded = decode(raw);
    GPON_CHECK_TRUE(decoded.crcValid);
    uint8_t referenced = 0;
    uint8_t index = 0;
    GPON_CHECK_TRUE(parseAcknowledge(decoded.message, referenced, index));
    GPON_CHECK_EQ(referenced, TYPE_DOWNSTREAM_KEY_SWITCHING_TIME);
    GPON_CHECK_EQ(index, 2u);
}
