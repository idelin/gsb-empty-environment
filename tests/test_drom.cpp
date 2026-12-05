#include "test_helpers.hpp"

#include <string>
#include <vector>

using namespace gsb;
using namespace gsb_test;

TEST_CASE("drom_valid_header_roundtrip") {
    Uuid uuid = deterministicUuid(7);
    std::vector<uint8_t> image = makeDrom(uuid, "Thunderbolt Dock");
    Result<DromImage> result = parseDrom(image);
    GSB_CHECK_OK(result);
    const DromImage& drom = result.value();
    GSB_CHECK_EQ(drom.version, static_cast<uint16_t>(1));
    GSB_CHECK_EQ(drom.header_size, static_cast<uint16_t>(32));
    GSB_CHECK_EQ(drom.total_length, static_cast<uint32_t>(image.size()));
    GSB_CHECK(drom.uuid == uuid);
    GSB_CHECK_EQ(drom.device_name, std::string("Thunderbolt Dock"));
    GSB_CHECK_EQ(drom.vendor_id, static_cast<uint16_t>(0x1234));
    GSB_CHECK_EQ(drom.device_id, static_cast<uint16_t>(0x5678));
    GSB_CHECK_EQ(drom.bytes.size(), image.size());
    GSB_CHECK_EQ(drom.uuid.to_string().size(), 36u);
}

TEST_CASE("drom_tampered_uuid_byte_intercepted_by_crc") {
    std::vector<uint8_t> image = makeDrom(deterministicUuid(1), "Dock");
    image[kDromUuidOffset] ^= 0x01;
    GSB_CHECK_ERROR(parseDrom(image), Error::DromCrcMismatch);
}

TEST_CASE("drom_tampered_payload_byte_intercepted_by_crc") {
    std::vector<uint8_t> image = makeDrom(deterministicUuid(2), "DockName");
    image[kDromPayloadOffset] ^= 0xFF; // vendor ID
    GSB_CHECK_ERROR(parseDrom(image), Error::DromCrcMismatch);
}

TEST_CASE("drom_tampered_crc_field_rejected") {
    std::vector<uint8_t> image = makeDrom(deterministicUuid(3), "Dock");
    image[kDromCrcOffset] ^= 0x80;
    GSB_CHECK_ERROR(parseDrom(image), Error::DromCrcMismatch);
}

TEST_CASE("drom_builder_bad_crc_rejected") {
    std::vector<uint8_t> image =
        DromBuilder().uuid(deterministicUuid(4)).buildWithBadCrc();
    GSB_CHECK_ERROR(parseDrom(image), Error::DromCrcMismatch);
}

TEST_CASE("drom_truncated_header_and_null_rejected") {
    std::vector<uint8_t> image = makeDrom(deterministicUuid(5));
    GSB_CHECK_ERROR(parseDrom(image.data(), 10), Error::DromTruncatedHeader);
    GSB_CHECK_ERROR(parseDrom(nullptr, 0), Error::DromNullPointer);
    GSB_CHECK_ERROR(parseDrom(image.data(), kDromHeaderSize - 1),
                    Error::DromTruncatedHeader);
}

TEST_CASE("drom_declared_length_beyond_buffer_rejected") {
    std::vector<uint8_t> image = makeDrom(deterministicUuid(6));
    GSB_CHECK_ERROR(parseDrom(image.data(), image.size() - 1),
                    Error::DromTruncatedImage);

    std::vector<uint8_t> inflated = image;
    writeLe32(inflated.data() + 8,
              static_cast<uint32_t>(image.size() + 64));
    GSB_CHECK_ERROR(parseDrom(inflated), Error::DromTruncatedImage);
}

TEST_CASE("drom_bad_magic_and_unsupported_version_rejected") {
    std::vector<uint8_t> magic_bad = makeDrom(deterministicUuid(8));
    magic_bad[0] = 'X';
    GSB_CHECK_ERROR(parseDrom(magic_bad), Error::DromBadMagic);

    std::vector<uint8_t> version_bad = makeDrom(deterministicUuid(9));
    writeLe16(version_bad.data() + 4, 99);
    GSB_CHECK_ERROR(parseDrom(version_bad), Error::DromUnsupportedVersion);

    std::vector<uint8_t> header_bad = makeDrom(deterministicUuid(10));
    writeLe16(header_bad.data() + 6, 24);
    GSB_CHECK_ERROR(parseDrom(header_bad), Error::DromBadHeaderLength);
}

TEST_CASE("drom_payload_length_crosses_boundary_rejected") {
    std::vector<uint8_t> image = makeDrom(deterministicUuid(11), "AB");
    GSB_CHECK_EQ(image.size(), static_cast<std::size_t>(39));
    image[36] = 200; // name length claims 200 bytes inside a 39-byte image
    const uint32_t crc = dromCrc32c(image.data(), image.size());
    writeLe32(image.data() + kDromCrcOffset, crc);
    GSB_CHECK_ERROR(parseDrom(image), Error::DromBadPayload);
}

TEST_CASE("drom_extra_bytes_after_declared_image_are_ignored") {
    std::vector<uint8_t> image = makeDrom(deterministicUuid(12), "Dock");
    std::vector<uint8_t> with_tail = image;
    with_tail.insert(with_tail.end(), {0x01, 0x02, 0x03, 0x04});
    Result<DromImage> result = parseDrom(with_tail);
    GSB_CHECK_OK(result);
    GSB_CHECK_EQ(result.value().total_length,
                 static_cast<uint32_t>(image.size()));
}

TEST_CASE("drom_uuid_string_roundtrip") {
    Uuid uuid = deterministicUuid(13);
    std::string text = uuid.to_string();
    Uuid parsed{};
    GSB_CHECK(Uuid::parse(text, parsed));
    GSB_CHECK(parsed == uuid);
    GSB_CHECK(!Uuid::parse("not-a-uuid", parsed));
}
