#include "ntag424/cmac.hpp"

#include "ntag424/aes128.hpp"

#include <algorithm>
#include <stdexcept>

namespace ntag424 {
namespace {

Bytes xorBlocks(const Bytes& left, const Bytes& right) {
    Bytes result(16);
    for (std::size_t i = 0; i < 16; ++i) {
        result[i] = static_cast<Byte>(left[i] ^ right[i]);
    }
    return result;
}

Bytes shiftLeftOne(const Bytes& value) {
    Bytes result(16, 0);
    Byte carry = 0;
    for (int i = 15; i >= 0; --i) {
        const Byte current = value[static_cast<std::size_t>(i)];
        result[static_cast<std::size_t>(i)] =
            static_cast<Byte>((current << 1) | carry);
        carry = static_cast<Byte>(current >> 7);
    }
    return result;
}

} // namespace

Bytes aesCmac(const Bytes& key, const Bytes& message) {
    if (key.size() != 16) {
        throw std::invalid_argument("CMAC key must be exactly 16 bytes");
    }

    const Aes128 cipher(key);
    const Bytes zeroBlock(16, 0);
    const Bytes subkeyBase = cipher.encryptBlock(zeroBlock);

    Bytes subkeyOne = shiftLeftOne(subkeyBase);
    if ((subkeyBase[0] & 0x80U) != 0) {
        subkeyOne[15] ^= static_cast<Byte>(0x87U);
    }

    Bytes subkeyTwo = shiftLeftOne(subkeyOne);
    if ((subkeyOne[0] & 0x80U) != 0) {
        subkeyTwo[15] ^= static_cast<Byte>(0x87U);
    }

    Bytes mac(16, 0);

    if (message.empty()) {
        Bytes paddedEmpty(16, 0);
        paddedEmpty[0] = static_cast<Byte>(0x80U);
        const Bytes finalBlock = xorBlocks(paddedEmpty, subkeyTwo);
        return cipher.encryptBlock(xorBlocks(mac, finalBlock));
    }

    const std::size_t blockCount = (message.size() + 15) / 16;
    for (std::size_t block = 0; block + 1 < blockCount; ++block) {
        Bytes current(16, 0);
        const std::size_t offset = block * 16;
        std::copy(message.begin() + static_cast<std::ptrdiff_t>(offset),
                  message.begin() + static_cast<std::ptrdiff_t>(offset + 16),
                  current.begin());
        mac = cipher.encryptBlock(xorBlocks(mac, current));
    }

    const std::size_t lastOffset = (blockCount - 1) * 16;
    const std::size_t remaining = message.size() - lastOffset;
    Bytes lastBlock(16, 0);
    std::copy(message.begin() + static_cast<std::ptrdiff_t>(lastOffset),
              message.end(), lastBlock.begin());

    if (remaining == 16) {
        lastBlock = xorBlocks(lastBlock, subkeyOne);
    } else {
        lastBlock[remaining] = static_cast<Byte>(0x80U);
        lastBlock = xorBlocks(lastBlock, subkeyTwo);
    }

    mac = cipher.encryptBlock(xorBlocks(mac, lastBlock));
    return mac;
}

std::array<Byte, 8> truncateCmacTag(const Bytes& fullMac, CmacTruncation mode) {
    if (fullMac.size() != 16) {
        throw std::invalid_argument("full CMAC must be exactly 16 bytes");
    }

    std::array<Byte, 8> result{};
    if (mode == CmacTruncation::FirstEightBytes) {
        std::copy(fullMac.begin(), fullMac.begin() + 8, result.begin());
        return result;
    }

    for (std::size_t i = 0; i < result.size(); ++i) {
        result[i] = fullMac[2 * i + 1];
    }
    return result;
}

Bytes truncatedCmac(const Bytes& fullMac, CmacTruncation mode) {
    const std::array<Byte, 8> tag = truncateCmacTag(fullMac, mode);
    return Bytes(tag.begin(), tag.end());
}

} // namespace ntag424
