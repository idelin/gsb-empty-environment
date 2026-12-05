#include "mioty/cmac.hpp"

#include "mioty/aes128.hpp"

namespace mioty {

namespace {

// Left-shift a 128-bit big-endian block; XOR Rb (0x87 in the low byte) when
// the most significant bit was set.
void cmacSubkeyShift(const std::array<std::uint8_t, 16>& input,
                     std::array<std::uint8_t, 16>& output,
                     bool applyRb) {
    std::array<std::uint8_t, 16> shifted{};
    std::uint8_t carry = 0;
    for (int i = 15; i >= 0; --i) {
        const std::uint8_t shiftedByte =
            static_cast<std::uint8_t>((static_cast<unsigned>(input[i]) << 1) | carry);
        carry = static_cast<std::uint8_t>(input[i] >> 7);
        shifted[i] = shiftedByte;
    }
    const bool overflow = (input[0] & 0x80u) != 0;
    if (applyRb && overflow) shifted[15] = static_cast<std::uint8_t>(shifted[15] ^ 0x87u);
    output = shifted;
}

} // namespace

std::array<std::uint8_t, CMAC_FULL_SIZE>
aes128Cmac(const std::array<std::uint8_t, AES_KEY_SIZE>& key,
            const std::uint8_t* message, std::size_t length) {
    const Aes128 cipher(key);

    const std::array<std::uint8_t, 16> zeroBlock{};
    const std::array<std::uint8_t, 16> l = cipher.encryptBlock(zeroBlock);

    std::array<std::uint8_t, 16> k1{};
    cmacSubkeyShift(l, k1, true);
    std::array<std::uint8_t, 16> k2{};
    cmacSubkeyShift(k1, k2, true);

    std::array<std::uint8_t, 16> x{};
    // An empty message still occupies one padded block (0x80 || 0x00...).
    std::size_t blockCount = (length + AES_BLOCK_SIZE - 1) / AES_BLOCK_SIZE;
    if (blockCount == 0) blockCount = 1;
    const std::size_t fullBlocks = length / 16;

    for (std::size_t block = 0; block < blockCount; ++block) {
        std::array<std::uint8_t, 16> m{};
        std::size_t chunk = 0;
        const std::size_t offset = block * 16;
        if (block < fullBlocks) {
            chunk = 16;
            for (std::size_t i = 0; i < 16; ++i) m[i] = message[offset + i];
            const bool lastComplete = (block == blockCount - 1) && (length % 16 == 0) && length != 0;
            if (lastComplete) {
                for (int i = 0; i < 16; ++i) m[i] = static_cast<std::uint8_t>(m[i] ^ k1[i]);
            }
        } else {
            chunk = length - offset;
            for (std::size_t i = 0; i < chunk; ++i) m[i] = message[offset + i];
            m[chunk] = 0x80u; // padding bit
            for (int i = 0; i < 16; ++i) m[i] = static_cast<std::uint8_t>(m[i] ^ k2[i]);
        }

        for (int i = 0; i < 16; ++i) x[i] = static_cast<std::uint8_t>(x[i] ^ m[i]);
        x = cipher.encryptBlock(x);
    }

    // Empty message: blockCount == 1, fullBlocks == 0, so the padded branch
    // handles M = 0x80 || 0x00... XOR K2 exactly as RFC 4493 requires.
    return x;
}

Bytes aes128CmacBytes(const Bytes& key, const Bytes& message) {
    Bytes tag(CMAC_FULL_SIZE, 0);
    if (key.size() != AES_KEY_SIZE) return tag;
    std::array<std::uint8_t, AES_KEY_SIZE> keyArray{};
    for (std::size_t i = 0; i < AES_KEY_SIZE; ++i) keyArray[i] = key[i];
    auto full = aes128Cmac(keyArray, message.data(), message.size());
    for (std::size_t i = 0; i < CMAC_FULL_SIZE; ++i) tag[i] = full[i];
    return tag;
}

Tag32 truncateCmac32(const std::array<std::uint8_t, CMAC_FULL_SIZE>& fullTag) {
    Tag32 tag{};
    for (std::size_t i = 0; i < TAG32_SIZE; ++i) tag[i] = fullTag[i];
    return tag;
}

Tag32 aes128CmacTag32(const std::array<std::uint8_t, AES_KEY_SIZE>& key,
                      const std::uint8_t* message, std::size_t length) {
    return truncateCmac32(aes128Cmac(key, message, length));
}

Tag32 aes128CmacTag32(const Bytes& key, const Bytes& message) {
    std::array<std::uint8_t, AES_KEY_SIZE> keyArray{};
    if (key.size() == AES_KEY_SIZE) {
        for (std::size_t i = 0; i < AES_KEY_SIZE; ++i) keyArray[i] = key[i];
    }
    return aes128CmacTag32(keyArray, message.data(), message.size());
}

bool tag32Equal(const Tag32& expected, const Tag32& actual) {
    return constantTimeEqual(expected.data(), actual.data(), TAG32_SIZE);
}

} // namespace mioty
