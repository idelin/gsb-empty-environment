// zio_eck_t tail verification, shared by uberblocks (1024-byte blocks) and
// gang block headers (512-byte blocks).
//
// Layout of the trailing 40 bytes (zio_eck_t):
//   [size-40, size-32)  zec_magic   = 0x210DA7AB10C7A11
//   [size-32, size)     zec_cksum   = 256-bit Fletcher-4
//
// Following the OpenZFS ZIO_CHECKSUM_LABEL convention, the checksum is a
// little-endian Fletcher-4 over the whole block with the 32-byte zec_cksum
// field replaced by the label verifier: the block's absolute physical byte
// offset replicated into all four 64-bit checksum words. This binds the
// checksum to the on-disk location so a block copied to a different slot
// cannot validate.
#ifndef ZFSV_ECK_H
#define ZFSV_ECK_H

#include <cstddef>
#include <cstdint>

#include "zfsv/types.h"

namespace zfsv {

// Verifier value placed into the zec_cksum field before checksumming.
Checksum label_verifier(uint64_t phys_offset);

// Returns true when the trailing zio_eck_t of `block` (of `block_size`
// bytes, located at absolute byte offset `phys_offset` in the image) has a
// valid zec_magic and a matching Fletcher-4 label checksum.
bool verify_eck_tail(const uint8_t* block, size_t block_size,
                     uint64_t phys_offset);

// Computes and stores the zio_eck_t tail (magic + checksum) for a block.
// Provided so embedders and tests can construct well-formed images.
void seal_eck_tail(uint8_t* block, size_t block_size, uint64_t phys_offset);

} // namespace zfsv

#endif // ZFSV_ECK_H
