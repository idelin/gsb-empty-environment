#pragma once

#include "mioty/common.hpp"

#include <array>
#include <cstdint>

namespace mioty {

// Counter block layout (16 bytes, big-endian):
//   bytes  0.. 7 : EUI-64
//   bytes  8..11 : 32-bit Packet Counter
//   byte      12 : direction bit (0x80 = Downlink, 0x00 = Uplink)
//   bytes 13..15 : block sequence number (0..2^24-1)
std::array<std::uint8_t, AES_BLOCK_SIZE> makeCtrCounterBlock(
    const Eui64& eui, std::uint32_t packetCounter, Direction direction,
    std::uint32_t blockIndex);

// AES-128-CTR stream XOR. Encryption and decryption are the same operation.
// The counter block is derived per block from the bound fields above; there is
// no integer counter wrap because the block index is an explicit field.
Error aes128CtrCrypt(const Bytes& key, const Eui64& eui,
                     std::uint32_t packetCounter, Direction direction,
                     const Bytes& input, Bytes& output);

Error aes128CtrCryptInPlace(const Bytes& key, const Eui64& eui,
                            std::uint32_t packetCounter, Direction direction,
                            std::uint8_t* data, std::size_t length);

} // namespace mioty
