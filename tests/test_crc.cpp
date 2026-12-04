#include "test_framework.hpp"

#include "xz_audit/crc.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <string>

using namespace xz_audit;

XZ_TEST(crc32_known_vectors) {
    const std::string empty;
    XZ_CHECK_EQ(crc32_ieee(reinterpret_cast<const std::uint8_t *>(empty.data()),
                           empty.size()),
                0x00000000u);

    const std::string abc = "123456789";
    XZ_CHECK_EQ(crc32_ieee(reinterpret_cast<const std::uint8_t *>(abc.data()),
                           abc.size()),
                0xCBF43926u);

    // CRC of the two Stream Flags bytes 00 04 as stored in real xz files.
    const std::uint8_t flags[2] = {0x00, 0x04};
    XZ_CHECK_EQ(crc32_ieee(flags, 2), 0x46B4D6E6u);

    // Streaming must equal one-shot.
    Crc32 streaming;
    streaming.update(flags, 1);
    streaming.update(flags + 1, 1);
    XZ_CHECK_EQ(streaming.finish(), 0x46B4D6E6u);
}

XZ_TEST(crc64_ecma_known_vector) {
    const std::string nine = "123456789";
    XZ_CHECK_EQ(crc64_ecma(reinterpret_cast<const std::uint8_t *>(nine.data()),
                           nine.size()),
                0x995DC9BBDF1939FAULL);

    const std::uint8_t data[] = {0x01, 0x02, 0x03, 0x04};
    Crc64 streaming;
    streaming.update(data, 2);
    streaming.update(data + 2, 2);
    XZ_CHECK_EQ(streaming.finish(), crc64_ecma(data, sizeof(data)));
}

XZ_TEST(crc32_matches_little_endian_field_convention) {
    // The library stores CRCs little-endian; verify the byte order helper
    // semantics used by the parser via a constructed field.
    const std::uint8_t body[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0x04};
    const std::uint32_t crc = crc32_ieee(body, sizeof(body));
    const std::uint8_t on_disk[4] = {
        static_cast<std::uint8_t>(crc & 0xFFu),
        static_cast<std::uint8_t>((crc >> 8) & 0xFFu),
        static_cast<std::uint8_t>((crc >> 16) & 0xFFu),
        static_cast<std::uint8_t>((crc >> 24) & 0xFFu)};
    XZ_CHECK_EQ(on_disk[0], 0xB1u);
    XZ_CHECK_EQ(on_disk[1], 0xC4u);
    XZ_CHECK_EQ(on_disk[2], 0x67u);
    XZ_CHECK_EQ(on_disk[3], 0xFBu);
}
