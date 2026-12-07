#include "pkmv2/cmac.hpp"

#include "pkmv2/aes.hpp"

namespace pkmv2 {

namespace {

void shiftLeftBlock(const FixedBytes<kCmacTagSize>& input,
                    FixedBytes<kCmacTagSize>& output) {
    Byte carry = 0;
    for (int i = static_cast<int>(kCmacTagSize) - 1; i >= 0; --i) {
        const Byte nextCarry = static_cast<Byte>(input[i] >> 7);
        output[i] = static_cast<Byte>((input[i] << 1) | carry);
        carry = nextCarry;
    }
}

void makeSubkeys(const FixedBytes<kAes128KeySize>& key,
                 FixedBytes<kCmacTagSize>& key1,
                 FixedBytes<kCmacTagSize>& key2) {
    const FixedBytes<kCmacTagSize> zero{};
    const FixedBytes<kCmacTagSize> lastBlock = Aes128::encryptBlock(key, zero);

    shiftLeftBlock(lastBlock, key1);
    if ((lastBlock[0] & 0x80U) != 0) {
        key1[kCmacTagSize - 1] ^= 0x87U;
    }

    shiftLeftBlock(key1, key2);
    if ((key1[0] & 0x80U) != 0) {
        key2[kCmacTagSize - 1] ^= 0x87U;
    }
}

void xorBlock(FixedBytes<kCmacTagSize>& state,
              const Byte* block) {
    for (std::size_t i = 0; i < kCmacTagSize; ++i) {
        state[i] ^= block[i];
    }
}

}  // namespace

FixedBytes<kCmacTagSize> aesCmac(const FixedBytes<kAes128KeySize>& key,
                                 const Byte* message, std::size_t length) {
    FixedBytes<kCmacTagSize> key1{};
    FixedBytes<kCmacTagSize> key2{};
    makeSubkeys(key, key1, key2);

    Aes128 cipher(key);
    FixedBytes<kCmacTagSize> mac{};

    const std::size_t completeBlocks = length / kCmacTagSize;
    const std::size_t remainder = length % kCmacTagSize;

    std::size_t processedBlocks = 0;
    if (length != 0 && remainder == 0) {
        for (std::size_t block = 0; block + 1 < completeBlocks; ++block) {
            xorBlock(mac, message + block * kCmacTagSize);
            cipher.encryptBlock(mac.data(), mac.data());
        }
        const Byte* last = message + (completeBlocks - 1) * kCmacTagSize;
        xorBlock(mac, last);
        xorBlock(mac, key1.data());
        cipher.encryptBlock(mac.data(), mac.data());
        return mac;
    }

    for (std::size_t block = 0; block < completeBlocks; ++block) {
        xorBlock(mac, message + block * kCmacTagSize);
        cipher.encryptBlock(mac.data(), mac.data());
        ++processedBlocks;
    }

    FixedBytes<kCmacTagSize> last{};
    if (remainder != 0) {
        for (std::size_t i = 0; i < remainder; ++i) {
            last[i] = message[processedBlocks * kCmacTagSize + i];
        }
        last[remainder] = 0x80U;
        xorBlock(last, key2.data());
    } else {
        last[0] = 0x80U;
        xorBlock(last, key2.data());
    }

    xorBlock(mac, last.data());
    cipher.encryptBlock(mac.data(), mac.data());
    return mac;
}

FixedBytes<kCmacTagSize> aesCmac(const FixedBytes<kAes128KeySize>& key,
                                 const Bytes& message) {
    return aesCmac(key, message.data(), message.size());
}

bool verifyAesCmac(const FixedBytes<kAes128KeySize>& key,
                   const Byte* message, std::size_t length,
                   const FixedBytes<kCmacTagSize>& expected) {
    const FixedBytes<kCmacTagSize> actual = aesCmac(key, message, length);
    return constantTimeEquals(actual, expected);
}

bool verifyAesCmac(const FixedBytes<kAes128KeySize>& key,
                   const Bytes& message,
                   const FixedBytes<kCmacTagSize>& expected) {
    return verifyAesCmac(key, message.data(), message.size(), expected);
}

}  // namespace pkmv2
