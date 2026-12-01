#include "mpgre/checksum.hpp"

#include "mpgre/byteio.hpp"

namespace mpgre {

namespace {

// Accumulates 16-bit big-endian words plus one possible odd trailing byte,
// then folds carries until the result fits in 16 bits.
std::uint32_t foldedSum(const std::uint8_t* data, std::size_t length) {
    std::uint32_t sum = 0;
    std::size_t offset = 0;
    for (; offset + 2 <= length; offset += 2) {
        sum += static_cast<std::uint32_t>(loadBe16(data + offset));
    }
    if (offset < length) {
        sum += static_cast<std::uint32_t>(data[offset]) << 8;
    }
    while ((sum >> 16) != 0U) {
        sum = (sum & 0x0000FFFFU) + (sum >> 16);
    }
    return sum;
}

} // namespace

std::uint16_t internetChecksum(const std::uint8_t* data, std::size_t length) {
    const std::uint32_t folded = foldedSum(data, length);
    return static_cast<std::uint16_t>(~folded & 0x0000FFFFU);
}

bool internetChecksumVerify(const std::uint8_t* data, std::size_t length) {
    return static_cast<std::uint16_t>(foldedSum(data, length)) == 0xFFFFU;
}

} // namespace mpgre
