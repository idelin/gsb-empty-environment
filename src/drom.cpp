#include "gsb/drom.hpp"
#include "gsb/crc32c.hpp"

#include <algorithm>
#include <cstring>
#include <utility>

namespace gsb {

uint16_t readLe16(const uint8_t* pointer) {
    return static_cast<uint16_t>(pointer[0]) |
           (static_cast<uint16_t>(pointer[1]) << 8);
}

uint32_t readLe32(const uint8_t* pointer) {
    return static_cast<uint32_t>(pointer[0]) |
           (static_cast<uint32_t>(pointer[1]) << 8) |
           (static_cast<uint32_t>(pointer[2]) << 16) |
           (static_cast<uint32_t>(pointer[3]) << 24);
}

void writeLe16(uint8_t* pointer, uint16_t value) {
    pointer[0] = static_cast<uint8_t>(value & 0xFFu);
    pointer[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

void writeLe32(uint8_t* pointer, uint32_t value) {
    pointer[0] = static_cast<uint8_t>(value & 0xFFu);
    pointer[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    pointer[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    pointer[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

uint32_t dromCrc32c(const uint8_t* image, std::size_t total_length) {
    if (image == nullptr || total_length < kDromHeaderSize) return 0;
    Crc32C crc;
    crc.update(image, kDromCrcOffset);
    const uint8_t zero_crc[4] = {0, 0, 0, 0};
    crc.update(zero_crc, sizeof(zero_crc));
    crc.update(image + kDromHeaderSize, total_length - kDromHeaderSize);
    return crc.finalize();
}

Result<DromImage> parseDrom(const uint8_t* data, std::size_t length) {
    if (data == nullptr) {
        return Result<DromImage>::failure(Error::DromNullPointer);
    }
    if (length < kDromHeaderSize) {
        return Result<DromImage>::failure(Error::DromTruncatedHeader);
    }

    static const uint8_t kMagic[4] = {'D', 'R', 'O', 'M'};
    if (std::memcmp(data, kMagic, sizeof(kMagic)) != 0) {
        return Result<DromImage>::failure(Error::DromBadMagic);
    }

    const uint16_t version = readLe16(data + 4);
    if (version != kDromVersion) {
        return Result<DromImage>::failure(Error::DromUnsupportedVersion);
    }

    const uint16_t header_size = readLe16(data + 6);
    if (header_size != kDromHeaderSize) {
        return Result<DromImage>::failure(Error::DromBadHeaderLength);
    }

    const uint32_t total_length = readLe32(data + 8);
    if (total_length < kDromHeaderSize) {
        return Result<DromImage>::failure(Error::DromLengthTooSmall);
    }
    if (static_cast<std::size_t>(total_length) > length) {
        // Declared image runs past the supplied buffer: truncation / tail
        // out-of-bounds.
        return Result<DromImage>::failure(Error::DromTruncatedImage);
    }

    const uint32_t stored_crc = readLe32(data + kDromCrcOffset);
    const uint32_t computed_crc =
        dromCrc32c(data, static_cast<std::size_t>(total_length));
    if (stored_crc != computed_crc) {
        return Result<DromImage>::failure(Error::DromCrcMismatch);
    }

    // Payload boundary validation: vendor(2) + device(2) + name_len(1) + name.
    if (static_cast<std::size_t>(total_length) <
        kDromPayloadOffset + 5) {
        return Result<DromImage>::failure(Error::DromBadPayload);
    }

    DromImage image;
    image.bytes.assign(data, data + total_length);
    image.stored_crc32c = stored_crc;
    image.version = version;
    image.header_size = header_size;
    image.total_length = total_length;
    std::memcpy(image.uuid.bytes.data(), data + kDromUuidOffset, 16);

    const uint8_t* payload = data + kDromPayloadOffset;
    image.vendor_id = readLe16(payload + 0);
    image.device_id = readLe16(payload + 2);
    const uint8_t name_length = payload[4];

    const std::size_t name_end = 5 + static_cast<std::size_t>(name_length);
    if (kDromPayloadOffset + name_end > static_cast<std::size_t>(total_length)) {
        return Result<DromImage>::failure(Error::DromBadPayload);
    }
    image.device_name.assign(
        reinterpret_cast<const char*>(payload + 5), name_length);

    return Result<DromImage>::success(std::move(image));
}

Result<DromImage> parseDrom(const std::vector<uint8_t>& image) {
    return parseDrom(image.data(), image.size());
}

std::vector<uint8_t> DromBuilder::build() const {
    const std::size_t name_length = std::min<std::size_t>(name_.size(), 255);
    const std::size_t total = kDromHeaderSize + 5 + name_length;
    std::vector<uint8_t> image(total, 0);

    static const uint8_t kMagic[4] = {'D', 'R', 'O', 'M'};
    std::memcpy(image.data(), kMagic, sizeof(kMagic));
    writeLe16(image.data() + 4, version_);
    writeLe16(image.data() + 6, kDromHeaderSize);
    writeLe32(image.data() + 8, static_cast<uint32_t>(total));
    std::memcpy(image.data() + kDromUuidOffset, uuid_.bytes.data(), 16);
    uint8_t* payload = image.data() + kDromPayloadOffset;
    writeLe16(payload + 0, vendor_id_);
    writeLe16(payload + 2, device_id_);
    payload[4] = static_cast<uint8_t>(name_length);
    if (name_length > 0) {
        std::memcpy(payload + 5, name_.data(), name_length);
    }

    // All bytes except the CRC field are now final; the CRC field itself is
    // zero in the freshly allocated image and is treated as zero by the
    // CRC coverage definition.
    const uint32_t crc = dromCrc32c(image.data(), total);
    writeLe32(image.data() + kDromCrcOffset, crc);
    return image;
}

std::vector<uint8_t> DromBuilder::buildWithBadCrc() const {
    std::vector<uint8_t> image = build();
    uint32_t crc = readLe32(image.data() + kDromCrcOffset);
    writeLe32(image.data() + kDromCrcOffset, crc ^ 0xFFFFFFFFu);
    return image;
}

} // namespace gsb
