#ifndef MPGRE_CHECKSUM_HPP
#define MPGRE_CHECKSUM_HPP

#include <cstddef>
#include <cstdint>

namespace mpgre {

// RFC 1071 Internet checksum: returns the one's-complement checksum value
// that should be stored in the header checksum field. The caller must have
// zeroed the checksum field before calling this over the covered segment.
// An odd trailing byte is treated as the high byte of a zero-padded word.
std::uint16_t internetChecksum(const std::uint8_t* data, std::size_t length);

// Receiver-side verification over a segment that already contains its
// checksum field: the folded one's-complement sum must be 0xFFFF.
bool internetChecksumVerify(const std::uint8_t* data, std::size_t length);

} // namespace mpgre

#endif // MPGRE_CHECKSUM_HPP
