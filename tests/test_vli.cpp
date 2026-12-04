#include "test_framework.hpp"

#include "xz_audit/vli.hpp"

#include <array>
#include <cstdint>
#include <vector>

using namespace xz_audit;

namespace {

VliStatus decode_hex(const std::string &hex, std::uint64_t &value,
                      std::size_t &len) {
    std::vector<std::uint8_t> bytes;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        unsigned int byte = 0;
        std::sscanf(hex.c_str() + i, "%2x", &byte);
        bytes.push_back(static_cast<std::uint8_t>(byte));
    }
    return decode_vli(bytes.data(), bytes.size(), value, len);
}

} // namespace

XZ_TEST(vli_canonical_round_trips) {
    const std::uint64_t values[] = {
        0, 1, 0x7F, 0x80, 0xFF, 0x100, 0x3FFF, 0x4000,
        0x1FFFFF, 0x200000, 1ULL << 20, 1ULL << 30,
        kVliMaxValue};
    for (std::uint64_t value : values) {
        std::uint8_t encoded[kVliMaxBytes];
        const std::size_t written = encode_vli(value, encoded);
        XZ_CHECK(written >= 1 && written <= 9);
        std::uint64_t decoded = 0;
        std::size_t read = 0;
        XZ_CHECK_EQ(decode_vli(encoded, written, decoded, read), VliStatus::Ok);
        XZ_CHECK_EQ(read, written);
        XZ_CHECK_EQ(decoded, value);
        XZ_CHECK_EQ(vli_encoded_size(value), written);
    }
}

XZ_TEST(vli_known_encodings) {
    std::uint64_t value = 0;
    std::size_t len = 0;
    XZ_CHECK_EQ(decode_hex("00", value, len), VliStatus::Ok);
    XZ_CHECK_EQ(value, 0u);
    XZ_CHECK_EQ(len, 1u);

    XZ_CHECK_EQ(decode_hex("7f", value, len), VliStatus::Ok);
    XZ_CHECK_EQ(value, 127u);

    XZ_CHECK_EQ(decode_hex("d002", value, len), VliStatus::Ok);
    XZ_CHECK_EQ(value, 336u); // real Index Unpadded Size from a sample
    XZ_CHECK_EQ(len, 2u);

    XZ_CHECK_EQ(decode_hex("80ac06", value, len), VliStatus::Ok);
    XZ_CHECK_EQ(value, 103936u); // real Index Uncompressed Size
    XZ_CHECK_EQ(len, 3u);

    // 2^63-1 encodes in exactly 9 bytes: FF FF FF FF FF FF FF FF 7F.
    XZ_CHECK_EQ(decode_hex("ffffffffffffffff7f", value, len), VliStatus::Ok);
    XZ_CHECK_EQ(value, kVliMaxValue);
    XZ_CHECK_EQ(len, 9u);
}

XZ_TEST(vli_truncation_is_rejected) {
    std::uint64_t value = 0;
    std::size_t len = 0;
    XZ_CHECK_EQ(decode_hex("80", value, len), VliStatus::Truncated);
    XZ_CHECK_EQ(decode_hex("ff80", value, len), VliStatus::Truncated);
    XZ_CHECK_EQ(decode_hex("ffff", value, len), VliStatus::Truncated);
}

XZ_TEST(vli_overflow_and_too_many_bytes_rejected) {
    std::uint64_t value = 0;
    std::size_t len = 0;
    // Ten bytes: nine continuation bytes followed by a final one.
    XZ_CHECK_EQ(decode_hex("ffffffffffffffffffff01", value, len),
                VliStatus::Overflow);
    // Nine bytes all carrying the continuation bit.
    XZ_CHECK_EQ(decode_hex("ffffffffffffffffffff", value, len),
                VliStatus::Overflow);
    // Values above 2^63-1 cannot be encoded canonically.
    std::uint8_t encoded[kVliMaxBytes];
    XZ_CHECK_EQ(encode_vli(kVliMaxValue + 1, encoded), 0u);
}

XZ_TEST(vli_non_canonical_encodings_rejected) {
    std::uint64_t value = 0;
    std::size_t len = 0;
    // Zero encoded with two bytes.
    XZ_CHECK_EQ(decode_hex("8000", value, len), VliStatus::NonCanonical);
    // Value 1 with a redundant high zero group: canonical form is "01".
    XZ_CHECK_EQ(decode_hex("8100", value, len), VliStatus::NonCanonical);
    // Small value with a 9-byte redundant representation.
    XZ_CHECK_EQ(decode_hex("808080808080808000", value, len),
                VliStatus::NonCanonical);
}
