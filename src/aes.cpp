#include "pkmv2/aes.hpp"

namespace pkmv2 {

namespace {

Byte gfMultiply(Byte left, Byte right) {
    Byte result = 0;
    while (right != 0) {
        if ((right & 1U) != 0) {
            result ^= left;
        }
        const Byte highBit = static_cast<Byte>(left & 0x80U);
        left = static_cast<Byte>(left << 1);
        if (highBit != 0) {
            left ^= 0x1BU;
        }
        right = static_cast<Byte>(right >> 1);
    }
    return result;
}

Byte gfInverse(Byte value) {
    if (value == 0) {
        return 0;
    }
    for (int candidate = 1; candidate < 256; ++candidate) {
        if (gfMultiply(value, static_cast<Byte>(candidate)) == 1) {
            return static_cast<Byte>(candidate);
        }
    }
    return 0;
}

Byte rotateLeft8(Byte value, int bits) {
    return static_cast<Byte>((value << bits) | (value >> (8 - bits)));
}

const FixedBytes<256>& sBox() {
    static const FixedBytes<256> table = [] {
        FixedBytes<256> generated{};
        for (int value = 0; value < 256; ++value) {
            const Byte inverse = gfInverse(static_cast<Byte>(value));
            generated[value] = static_cast<Byte>(
                inverse ^ rotateLeft8(inverse, 1) ^ rotateLeft8(inverse, 2) ^
                rotateLeft8(inverse, 3) ^ rotateLeft8(inverse, 4) ^ 0x63U);
        }
        return generated;
    }();
    return table;
}

std::uint32_t subWord(std::uint32_t word) {
    const auto& box = sBox();
    return (static_cast<std::uint32_t>(box[(word >> 24) & 0xFFU]) << 24) |
           (static_cast<std::uint32_t>(box[(word >> 16) & 0xFFU]) << 16) |
           (static_cast<std::uint32_t>(box[(word >> 8) & 0xFFU]) << 8) |
           static_cast<std::uint32_t>(box[word & 0xFFU]);
}

void addRoundKey(Byte state[kAesBlockSize], const Byte* roundKey) {
    for (std::size_t i = 0; i < kAesBlockSize; ++i) {
        state[i] ^= roundKey[i];
    }
}

void mixColumns(Byte state[kAesBlockSize]) {
    for (std::size_t column = 0; column < 4; ++column) {
        Byte* columnBytes = state + column * 4;
        const Byte a0 = columnBytes[0];
        const Byte a1 = columnBytes[1];
        const Byte a2 = columnBytes[2];
        const Byte a3 = columnBytes[3];

        columnBytes[0] = static_cast<Byte>(gfMultiply(a0, 2) ^ gfMultiply(a1, 3) ^
                                           a2 ^ a3);
        columnBytes[1] = static_cast<Byte>(a0 ^ gfMultiply(a1, 2) ^
                                           gfMultiply(a2, 3) ^ a3);
        columnBytes[2] = static_cast<Byte>(a0 ^ a1 ^ gfMultiply(a2, 2) ^
                                           gfMultiply(a3, 3));
        columnBytes[3] = static_cast<Byte>(gfMultiply(a0, 3) ^ a1 ^ a2 ^
                                           gfMultiply(a3, 2));
    }
}

}  // namespace

Aes128::Aes128(const FixedBytes<kAes128KeySize>& key) {
    static constexpr std::uint8_t kRcon[11] = {
        0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36};

    std::uint32_t words[44] = {};
    for (int i = 0; i < 4; ++i) {
        words[i] = loadBe32(key.data() + i * 4);
    }

    for (int i = 4; i < 44; ++i) {
        std::uint32_t temp = words[i - 1];
        if (i % 4 == 0) {
            temp = (temp << 8) | (temp >> 24);
            temp = subWord(temp);
            temp ^= static_cast<std::uint32_t>(kRcon[i / 4]) << 24;
        }
        words[i] = words[i - 4] ^ temp;
    }

    Byte* keyBytes = roundKeys_.data();
    for (int round = 0; round <= 10; ++round) {
        for (int column = 0; column < 4; ++column) {
            storeBe32(keyBytes + round * kAesBlockSize + column * 4,
                      words[round * 4 + column]);
        }
    }
}

void Aes128::encryptBlock(const Byte plaintext[kAesBlockSize],
                          Byte ciphertext[kAesBlockSize]) const {
    Byte state[kAesBlockSize];
    for (std::size_t i = 0; i < kAesBlockSize; ++i) {
        state[i] = plaintext[i];
    }

    const Byte* roundKeys = roundKeys_.data();
    addRoundKey(state, roundKeys);

    const auto& box = sBox();
    for (int round = 1; round <= 10; ++round) {
        for (Byte& value : state) {
            value = box[value];
        }

        Byte shifted[kAesBlockSize]{};
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                shifted[row + 4 * column] =
                    state[row + 4 * ((column + row) % 4)];
            }
        }
        for (std::size_t i = 0; i < kAesBlockSize; ++i) {
            state[i] = shifted[i];
        }

        if (round != 10) {
            mixColumns(state);
        }
        addRoundKey(state, roundKeys + round * kAesBlockSize);
    }

    for (std::size_t i = 0; i < kAesBlockSize; ++i) {
        ciphertext[i] = state[i];
    }
}

FixedBytes<kAesBlockSize> Aes128::encryptBlock(
    const FixedBytes<kAes128KeySize>& key,
    const FixedBytes<kAesBlockSize>& plaintext) {
    Aes128 cipher(key);
    FixedBytes<kAesBlockSize> ciphertext{};
    cipher.encryptBlock(plaintext.data(), ciphertext.data());
    return ciphertext;
}

}  // namespace pkmv2
