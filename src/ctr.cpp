#include "mioty/ctr.hpp"

#include "mioty/aes128.hpp"

namespace mioty {

std::array<std::uint8_t, AES_BLOCK_SIZE> makeCtrCounterBlock(
    const Eui64& eui, std::uint32_t packetCounter, Direction direction,
    std::uint32_t blockIndex) {
    std::array<std::uint8_t, AES_BLOCK_SIZE> block{};
    for (std::size_t i = 0; i < EUI64_SIZE; ++i) block[i] = eui[i];
    storeBe32(block.data() + 8, packetCounter);
    block[12] = (direction == Direction::Downlink) ? 0x80u : 0x00u;
    block[13] = static_cast<std::uint8_t>((blockIndex >> 16) & 0xFFu);
    block[14] = static_cast<std::uint8_t>((blockIndex >> 8) & 0xFFu);
    block[15] = static_cast<std::uint8_t>(blockIndex & 0xFFu);
    return block;
}

Error aes128CtrCryptInPlace(const Bytes& key, const Eui64& eui,
                            std::uint32_t packetCounter, Direction direction,
                            std::uint8_t* data, std::size_t length) {
    if (key.size() != AES_KEY_SIZE) return Error::BadKeyLength;
    const std::uint32_t blockCount =
        static_cast<std::uint32_t>((length + AES_BLOCK_SIZE - 1) / AES_BLOCK_SIZE);
    if (blockCount > 0x01000000u) return Error::BlockIndexOverflow;

    const Aes128 cipher(key);
    std::size_t offset = 0;
    std::uint32_t blockIndex = 0;
    while (offset < length) {
        const auto counterBlock =
            makeCtrCounterBlock(eui, packetCounter, direction, blockIndex);
        const auto keystream = cipher.encryptBlock(counterBlock);
        const std::size_t chunk =
            (length - offset < AES_BLOCK_SIZE) ? (length - offset) : AES_BLOCK_SIZE;
        for (std::size_t i = 0; i < chunk; ++i) {
            data[offset + i] = static_cast<std::uint8_t>(data[offset + i] ^ keystream[i]);
        }
        offset += chunk;
        ++blockIndex;
    }
    return Error::Ok;
}

Error aes128CtrCrypt(const Bytes& key, const Eui64& eui,
                     std::uint32_t packetCounter, Direction direction,
                     const Bytes& input, Bytes& output) {
    output = input;
    return aes128CtrCryptInPlace(key, eui, packetCounter, direction,
                                 output.data(), output.size());
}

} // namespace mioty
