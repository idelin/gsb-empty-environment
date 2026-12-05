#include "wmbus/cmac.hpp"

#include "wmbus/aes128.hpp"

#include <cstring>

namespace wmbus {

namespace {

constexpr Byte kRb = 0x87;

// Left-shift a 16-byte big-endian block by one bit; returns the overflow
// bit (the original most-significant bit).
Byte leftShiftBlock(Byte block[16]) {
    Byte overflow = static_cast<Byte>((block[0] >> 7) & 0x01u);
    Byte carry = 0;
    for (int i = 15; i >= 0; --i) {
        Byte nextCarry = static_cast<Byte>((block[i] >> 7) & 0x01u);
        block[i] = static_cast<Byte>((static_cast<unsigned>(block[i]) << 1) |
                                     carry);
        block[i] &= 0xFFu;
        carry = nextCarry;
    }
    return overflow;
}

void generateSubkeys(const Aes128& cipher, Byte k1[16], Byte k2[16]) {
    Byte zero[16]{};
    Byte l[16];
    cipher.encryptBlock(zero, l);

    Byte overflowK1 = leftShiftBlock(l);
    std::memcpy(k1, l, 16);
    if (overflowK1 != 0) {
        k1[15] = static_cast<Byte>(k1[15] ^ kRb);
    }

    Byte shiftedK1[16];
    std::memcpy(shiftedK1, k1, 16);
    Byte overflowK2 = leftShiftBlock(shiftedK1);
    std::memcpy(k2, shiftedK1, 16);
    if (overflowK2 != 0) {
        k2[15] = static_cast<Byte>(k2[15] ^ kRb);
    }
}

} // namespace

Bytes aesCmac(const Bytes& key, const Byte* message, std::size_t length) {
    if (key.size() != 16) {
        return Bytes();
    }
    Aes128 cipher(key);
    if (!cipher.valid()) {
        return Bytes();
    }

    Byte k1[16];
    Byte k2[16];
    generateSubkeys(cipher, k1, k2);

    Byte mac[16]{};
    const std::size_t fullBlocks = length / 16;
    const std::size_t remainder = length % 16;

    auto processBlock = [&](const Byte block[16]) {
        Byte chained[16];
        for (int i = 0; i < 16; ++i) {
            chained[i] = static_cast<Byte>(mac[i] ^ block[i]);
        }
        cipher.encryptBlock(chained, mac);
    };

    if (length == 0) {
        Byte last[16]{};
        last[0] = 0x80;
        for (int i = 0; i < 16; ++i) {
            last[i] = static_cast<Byte>(last[i] ^ k2[i]);
        }
        processBlock(last);
        return Bytes(mac, mac + 16);
    }

    if (remainder == 0) {
        // All blocks are full; process every block except the last, which is
        // XORed with K1 before chaining.
        for (std::size_t block = 0; block + 1 < fullBlocks; ++block) {
            processBlock(message + block * 16);
        }
        Byte last[16];
        const Byte* finalBlock = message + (fullBlocks - 1) * 16;
        for (int i = 0; i < 16; ++i) {
            last[i] = static_cast<Byte>(finalBlock[i] ^ k1[i]);
        }
        processBlock(last);
    } else {
        for (std::size_t block = 0; block < fullBlocks; ++block) {
            processBlock(message + block * 16);
        }
        Byte last[16]{};
        const Byte* tail = message + fullBlocks * 16;
        for (std::size_t i = 0; i < remainder; ++i) {
            last[i] = tail[i];
        }
        last[remainder] = 0x80;
        for (int i = 0; i < 16; ++i) {
            last[i] = static_cast<Byte>(last[i] ^ k2[i]);
        }
        processBlock(last);
    }

    return Bytes(mac, mac + 16);
}

Bytes aesCmac(const Bytes& key, ByteView message) {
    return aesCmac(key, message.data(), message.size());
}

Bytes aesCmac(const Bytes& key, const Bytes& message) {
    return aesCmac(key, message.data(), message.size());
}

Bytes aesCmacTruncated(const Bytes& key, ByteView message,
                      std::size_t truncatedLength) {
    Bytes full = aesCmac(key, message);
    if (full.empty() || truncatedLength > full.size()) {
        return Bytes();
    }
    return Bytes(full.begin(), full.begin() + static_cast<std::ptrdiff_t>(truncatedLength));
}

} // namespace wmbus
