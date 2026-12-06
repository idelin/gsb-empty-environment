#include "felica/crypto.hpp"

#include <algorithm>
#include <vector>

namespace felica {
namespace {

Block xorBlocks(const Block& lhs, const Block& rhs) noexcept {
    Block result{};
    for (std::size_t i = 0; i < kBlockSize; ++i) {
        result[i] = static_cast<Byte>(lhs[i] ^ rhs[i]);
    }
    return result;
}

Block leftShiftOne(const Block& input) noexcept {
    Block result{};
    Byte carry = 0;
    for (std::size_t i = kBlockSize; i-- > 0;) {
        const Byte next_carry = static_cast<Byte>(input[i] >> 7);
        result[i] = static_cast<Byte>((input[i] << 1) | carry);
        carry = next_carry;
    }
    return result;
}

}  // namespace

Block aes128Cmac(const Key& key, const Byte* data, std::size_t size) {
    Aes128 aes(key);
    const Block zero{};
    const Block l = aes.encryptBlock(zero);

    Block k1 = leftShiftOne(l);
    if ((l[0] & 0x80U) != 0U) {
        k1[15] ^= 0x87U;
    }

    Block k2 = leftShiftOne(k1);
    if ((k1[0] & 0x80U) != 0U) {
        k2[15] ^= 0x87U;
    }

    const std::size_t block_count = size == 0 ? 1 : (size + kBlockSize - 1) / kBlockSize;
    const bool complete = size != 0 && size % kBlockSize == 0;
    Block previous{};

    for (std::size_t block = 0; block + 1 < block_count; ++block) {
        Block message{};
        std::copy(data + block * kBlockSize,
                  data + block * kBlockSize + kBlockSize,
                  message.begin());
        const Block input = xorBlocks(previous, message);
        previous = aes.encryptBlock(input);
    }

    Block last{};
    if (complete) {
        const std::size_t offset = (block_count - 1) * kBlockSize;
        std::copy(data + offset, data + offset + kBlockSize, last.begin());
        last = xorBlocks(last, k1);
    } else {
        const std::size_t offset = (block_count - 1) * kBlockSize;
        const std::size_t remaining = size - offset;
        if (remaining != 0) {
            std::copy(data + offset, data + offset + remaining, last.begin());
        }
        last[remaining] = 0x80U;
        last = xorBlocks(last, k2);
    }

    return aes.encryptBlock(xorBlocks(previous, last));
}

Block aes128Cmac(const Key& key, const std::vector<Byte>& data) {
    return aes128Cmac(key, data.data(), data.size());
}

Mac aes128CmacTruncated8(const Key& key, const Byte* data, std::size_t size) {
    const Block full = aes128Cmac(key, data, size);
    Mac truncated{};
    std::copy(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(kMacSize),
              truncated.begin());
    return truncated;
}

Mac aes128CmacTruncated8(const Key& key, const std::vector<Byte>& data) {
    return aes128CmacTruncated8(key, data.data(), data.size());
}

}  // namespace felica
