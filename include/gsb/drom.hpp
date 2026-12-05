#pragma once

#include "gsb/types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace gsb {

// DROM v1 binary layout (all multi-byte integers little-endian):
//
//   offset  size  field
//   0       4     magic "DROM" (0x44 0x52 0x4F 0x4D)
//   4       2     format version (currently 1)
//   6       2     header size (fixed 32)
//   8       4     total image length in bytes (header + payload)
//   12      16    128-bit device UUID
//   28      4     CRC-32C over the whole image with this field zeroed
//   32      2     vendor ID
//   34      2     device ID
//   36      1     device name length N
//   37      N     device name (UTF-8)
//   37+N    ...   optional trailing payload bytes

constexpr uint16_t kDromVersion = 1;
constexpr uint16_t kDromHeaderSize = 32;
constexpr std::size_t kDromCrcOffset = 28;
constexpr std::size_t kDromUuidOffset = 12;
constexpr std::size_t kDromPayloadOffset = 32;

struct DromImage {
    // Canonical validated image bytes (exactly totalLength bytes).
    std::vector<uint8_t> bytes;

    uint32_t stored_crc32c = 0;
    uint16_t version = 0;
    uint16_t header_size = 0;
    uint32_t total_length = 0;
    Uuid uuid{};

    uint16_t vendor_id = 0;
    uint16_t device_id = 0;
    std::string device_name;
};

// Parses and validates a DROM image. Rejects null/short buffers, bad magic,
// unsupported version, inconsistent length boundaries and CRC mismatches.
Result<DromImage> parseDrom(const uint8_t* data, std::size_t length);
Result<DromImage> parseDrom(const std::vector<uint8_t>& image);

// CRC-32C used by DROM: covers [0,28), four zero bytes in place of the CRC
// field, and [32, total_length). Requires total_length >= 32.
uint32_t dromCrc32c(const uint8_t* image, std::size_t total_length);

// Builds well-formed DROM images (used by tests and host-side tooling).
class DromBuilder {
public:
    DromBuilder& uuid(const Uuid& value) {
        uuid_ = value;
        return *this;
    }
    DromBuilder& version(uint16_t value) {
        version_ = value;
        return *this;
    }
    DromBuilder& vendorId(uint16_t value) {
        vendor_id_ = value;
        return *this;
    }
    DromBuilder& deviceId(uint16_t value) {
        device_id_ = value;
        return *this;
    }
    DromBuilder& deviceName(std::string value) {
        name_ = std::move(value);
        return *this;
    }

    // Produces an image with a correct CRC-32C.
    std::vector<uint8_t> build() const;

    // Produces an image whose CRC field does not match the contents.
    std::vector<uint8_t> buildWithBadCrc() const;

private:
    Uuid uuid_{};
    uint16_t version_ = kDromVersion;
    uint16_t vendor_id_ = 0x1234;
    uint16_t device_id_ = 0x5678;
    std::string name_ = "GSB-Dock";
};

// Little-endian helpers.
uint16_t readLe16(const uint8_t* pointer);
uint32_t readLe32(const uint8_t* pointer);
void writeLe16(uint8_t* pointer, uint16_t value);
void writeLe32(uint8_t* pointer, uint32_t value);

} // namespace gsb
