#pragma once

#include <cstddef>
#include <cstdint>

namespace gsb {

// CRC-32C (Castagnoli, polynomial 0x1EDC6F41 / reflected 0x82F63B78).
// One-shot standard checksum: init 0xFFFFFFFF, final XOR 0xFFFFFFFF.
uint32_t crc32c(const uint8_t* data, std::size_t length);

// Streaming CRC-32C.
class Crc32C {
public:
    Crc32C() : crc_(0xFFFFFFFFu) {}

    void update(const uint8_t* data, std::size_t length);

    // Standard checksum value (final XOR applied).
    uint32_t finalize() const { return crc_ ^ 0xFFFFFFFFu; }

    // Raw running register (no final XOR).
    uint32_t raw() const { return crc_; }

private:
    uint32_t crc_;
};

} // namespace gsb
