#include "test_framework.hpp"

#include <array>
#include <vector>

#include "gpon/counter.hpp"
#include "gpon/gem_cipher.hpp"
#include "gpon/secure.hpp"

using namespace gponsec;

static std::vector<uint8_t> blockVector(const std::array<uint8_t, 16>& block) {
    return std::vector<uint8_t>(block.begin(), block.end());
}

GPON_TEST(gpon_counter_block_matches_standard_replication) {
    GPON_CHECK_HEX_EQ(blockVector(gponCounterBlock(0, 0)),
                      "00000000000000000000000000000000");
    GPON_CHECK_HEX_EQ(blockVector(gponCounterBlock(1, 0)),
                      "00001000000000004000000000010000");
    GPON_CHECK_HEX_EQ(blockVector(gponCounterBlock(GPON_SFC_MASK, GPON_IFC_MASK)),
                      "ffffffffffffffffffffffffffffffff");
    GPON_CHECK_HEX_EQ(blockVector(gponCounterBlock(12345, 7)),
                      "0303900070000c0e4001c00030390007");
    GPON_CHECK_HEX_EQ(blockVector(gponCounterBlock(100, 0x10)),
                      "00064001000000190004000000640010");
}

GPON_TEST(ifc_and_ident_helpers) {
    GPON_CHECK_EQ(ifcFromByteOffset(0), 0u);
    GPON_CHECK_EQ(ifcFromByteOffset(3), 0u);
    GPON_CHECK_EQ(ifcFromByteOffset(4), 1u);
    GPON_CHECK_EQ(ifcFromByteOffset(16), 4u);
    GPON_CHECK_EQ(ifcFromByteOffset(0xFFFF * 4 + 2), 0xFFFFu);

    const uint32_t ident = encodeIdent(0x1234567, true, false);
    uint32_t sfc = 0;
    bool fec = false;
    bool reserved = false;
    decodeIdent(ident, sfc, fec, reserved);
    GPON_CHECK_EQ(sfc, 0x1234567u);
    GPON_CHECK_TRUE(fec);
    GPON_CHECK_FALSE(reserved);

    // SFC is truncated to 30 bits when encoding.
    GPON_CHECK_EQ(encodeIdent(0xFFFFFFFFu), 0x3FFFFFFFu);
    GPON_CHECK_EQ(GPON_PSYNC_PATTERN, 0xB6AB31E0u);
}

GPON_TEST(gpon_ctr_kat_matches_independent_vector) {
    Key128 key{};
    GPON_CHECK(parseHexKey("000102030405060708090a0b0c0d0e0f", key));

    std::vector<uint8_t> plaintext(64);
    for (size_t i = 0; i < plaintext.size(); ++i) plaintext[i] = static_cast<uint8_t>(i);

    const GemCounterContext context{100, 0x10};
    const std::vector<uint8_t> ciphertext = cryptGponGemPayload(
        key, plaintext.data(), plaintext.size(), context);
    GPON_CHECK_HEX_EQ(ciphertext,
        "0db4f4779d5cbc9d8a9e803f67e0ca4b"
        "f902936017a727080521422bfdc271e9"
        "e3cf33de9f34fe84a8795a9d80ec4887"
        "adbd37e7cfd49c1be525d68cc3934c7f");

    // Round trip through the stateful cipher.
    GemPayloadCipher cipher(key, 1);
    const std::vector<uint8_t> recovered = cipher.crypt(ciphertext, context);
    GPON_CHECK(std::equal(recovered.begin(), recovered.end(), plaintext.begin()));
    GPON_CHECK_EQ(cipher.generation(), 1u);

    // Different SFC or IFC must produce a different keystream.
    const std::vector<uint8_t> otherSfc =
        cipher.crypt(plaintext, GemCounterContext{101, 0x10});
    GPON_CHECK_FALSE(std::equal(otherSfc.begin(), otherSfc.end(), plaintext.begin()));
    const std::vector<uint8_t> otherIfc =
        cipher.crypt(plaintext, GemCounterContext{100, 0x11});
    GPON_CHECK_FALSE(std::equal(otherIfc.begin(), otherIfc.end(), plaintext.begin()));
}
