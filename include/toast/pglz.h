#ifndef TOAST_PGLZ_H
#define TOAST_PGLZ_H

#include "toast/types.h"

#include <cstddef>
#include <cstdint>

namespace toast {
namespace pglz {

// PGLZ-family LZ77 stream format (self-contained, no third-party code):
//
//   stream      := group*
//   group       := control_byte item{0..8}
//   control_byte: bit i (LSB first) describes item i:
//                   0 -> literal: one raw byte follows
//                   1 -> match:   token as below
//   match token := b0 b1 [b2]
//                   b0 = ((encoded_offset_high_nibble) << 4) | length_code
//                   b1 = encoded_offset_low_byte
//                   encoded_offset = ((b0 >> 4) & 0x0F) << 8 | b1  (0..4095)
//                   distance       = encoded_offset + 1            (1..4096)
//                   length_code 0..14 -> match length = 3 + length_code (3..17)
//                   length_code 15    -> b2 follows, length = 18 + b2 (18..273)
//
// The decompressor knows the expected logical size (stored alongside every
// compressed value), so unused trailing control bits never produce items.

constexpr std::size_t kWindowSize = 4096;
constexpr std::size_t kMinMatchLength = 3;
constexpr std::size_t kMaxMatchLength = 273;

// Compress a raw byte range. Returns the encoded PGLZ stream (which may be
// slightly larger than the input for incompressible data; callers apply the
// minimum-gain policy before accepting it).
Bytes compress(const std::uint8_t* data, std::size_t size);
Bytes compress(const Bytes& data);

// Decompress a PGLZ stream whose original logical size is known. Throws
// ToastError(ErrorCode::CorruptData) on truncation or malformed tokens.
Bytes decompress(const std::uint8_t* data, std::size_t size, std::size_t expectedSize);
Bytes decompress(const Bytes& stream, std::size_t expectedSize);

// Minimum-gain acceptance rule shared by the scheduler: compression is kept
// only when the fraction of saved bytes is at least minGain (and the stream
// is actually shorter). minGain is in [0,1], e.g. 0.25 for 25%.
bool meetsMinGain(std::size_t rawSize, std::size_t compressedSize, double minGain);

}  // namespace pglz
}  // namespace toast

#endif  // TOAST_PGLZ_H
