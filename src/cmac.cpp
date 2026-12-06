#include "scp03/scp03.hpp"

#include <cstring>

namespace {

scp03::Block leftShiftOne(const scp03::Block& input) noexcept {
    scp03::Block output{};
    const bool carry = (input[0] & 0x80U) != 0U;

    for (std::size_t index = 0; index < 15; ++index) {
        output[index] = static_cast<std::uint8_t>(
            (static_cast<std::uint8_t>(input[index] << 1U)) |
            static_cast<std::uint8_t>(input[index + 1] >> 7U));
    }
    output[15] = static_cast<std::uint8_t>(input[15] << 1U);

    if (carry) {
        output[15] = static_cast<std::uint8_t>(output[15] ^ 0x87U);
    }
    return output;
}

scp03::Block xorBlock(const scp03::Block& lhs, const scp03::Block& rhs) noexcept {
    scp03::Block output{};
    for (std::size_t index = 0; index < output.size(); ++index) {
        output[index] = static_cast<std::uint8_t>(lhs[index] ^ rhs[index]);
    }
    return output;
}

} // namespace

namespace scp03 {

Block aesCmac(const Block& key, const Bytes& message) {
    const Block zero{};
    const Block subkey1 = leftShiftOne(aes128EncryptBlock(key, zero));
    const Block subkey2 = leftShiftOne(subkey1);

    const std::size_t blockCount = message.empty() ? 1U : (message.size() + 15U) / 16U;
    const bool lastBlockComplete = !message.empty() && (message.size() % 16U == 0U);

    Block chaining{};
    for (std::size_t blockIndex = 0; blockIndex + 1 < blockCount; ++blockIndex) {
        Block block{};
        std::memcpy(block.data(), message.data() + blockIndex * 16U, 16U);
        chaining = aes128EncryptBlock(key, xorBlock(chaining, block));
    }

    Block lastBlock{};
    const std::size_t lastOffset = (blockCount - 1U) * 16U;
    const std::size_t lastSize =
        message.size() > lastOffset ? message.size() - lastOffset : 0U;

    if (lastSize > 0U) {
        std::memcpy(lastBlock.data(), message.data() + lastOffset, lastSize);
    }

    if (lastBlockComplete) {
        lastBlock = xorBlock(lastBlock, subkey1);
    } else {
        lastBlock[lastSize] = static_cast<std::uint8_t>(lastBlock[lastSize] ^ 0x80U);
        lastBlock = xorBlock(lastBlock, subkey2);
    }

    return aes128EncryptBlock(key, xorBlock(chaining, lastBlock));
}

} // namespace scp03
