#include "ti/secure/firmware.hpp"

#include "ti/secure/der.hpp"

#include <array>
#include <cstdint>
#include <cstring>

namespace ti::secure {
namespace {

constexpr std::array<std::uint8_t, 4> kFirmwareMagic = {'T', 'I', 'H', 'S'};
constexpr std::uint32_t kFirmwareVersion = 1;
constexpr std::uint32_t kMinimumHeaderSize = 32;

std::uint32_t read_le32(ByteView image, std::size_t offset) {
    return static_cast<std::uint32_t>(image[offset]) |
           (static_cast<std::uint32_t>(image[offset + 1]) << 8u) |
           (static_cast<std::uint32_t>(image[offset + 2]) << 16u) |
           (static_cast<std::uint32_t>(image[offset + 3]) << 24u);
}

}  // namespace

Result<FirmwareView> extract_firmware(ByteView image) {
    if (image.size() < 4) {
        return make_error(ErrorCode::FirmwareRangeInvalid,
                          "firmware image is too short", image.size());
    }

    const bool has_magic = std::memcmp(image.data(), kFirmwareMagic.data(), 4) == 0;
    if (!has_magic) {
        std::size_t certificate_length = 0;
        Result<der::Node> certificate_prefix =
            der::parse_prefix(image, certificate_length);
        if (!certificate_prefix) {
            return certificate_prefix.error();
        }
        return FirmwareView{
            image.subview(0, certificate_length),
            image.subview(certificate_length, image.size() - certificate_length)};
    }

    if (image.size() < kMinimumHeaderSize) {
        return make_error(ErrorCode::FirmwareHeaderInvalid,
                          "TIHS header is truncated", image.size());
    }

    const std::uint32_t version = read_le32(image, 4);
    const std::uint32_t header_size = read_le32(image, 8);
    const std::uint32_t certificate_offset = read_le32(image, 12);
    const std::uint32_t certificate_length = read_le32(image, 16);
    const std::uint32_t payload_offset = read_le32(image, 20);
    const std::uint32_t payload_length = read_le32(image, 24);
    const std::uint32_t reserved_flags = read_le32(image, 28);

    if (version != kFirmwareVersion) {
        return make_error(ErrorCode::FirmwareHeaderInvalid,
                          "unsupported TIHS firmware header version", 4);
    }
    if (header_size < kMinimumHeaderSize || header_size > image.size()) {
        return make_error(ErrorCode::FirmwareHeaderInvalid,
                          "invalid TIHS header size", 8);
    }
    if (reserved_flags != 0) {
        return make_error(ErrorCode::FirmwareHeaderInvalid,
                          "reserved TIHS flags must be zero", 28);
    }
    if (certificate_offset < header_size ||
        payload_offset < header_size ||
        certificate_length == 0) {
        return make_error(ErrorCode::FirmwareHeaderInvalid,
                          "invalid certificate/payload offset or length", 12);
    }

    const std::uint64_t certificate_start = certificate_offset;
    const std::uint64_t certificate_end =
        certificate_start + certificate_length;
    const std::uint64_t payload_start = payload_offset;
    const std::uint64_t payload_end = payload_start + payload_length;

    if (certificate_end > image.size() || payload_end > image.size()) {
        return make_error(ErrorCode::FirmwareRangeInvalid,
                          "certificate or payload extends beyond image",
                          12);
    }
    if (payload_length != 0 && certificate_start < payload_end &&
        payload_start < certificate_end) {
        return make_error(ErrorCode::FirmwareRangeInvalid,
                          "certificate and payload ranges overlap", 12);
    }

    return FirmwareView{
        image.subview(certificate_offset, certificate_length),
        image.subview(payload_offset, payload_length)};
}

}  // namespace ti::secure
