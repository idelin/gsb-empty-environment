#include "ntag424/aes128.hpp"

#include <stdexcept>

namespace ntag424 {
namespace {

Byte gfMultiply(Byte left, Byte right) {
    Byte result = 0;
    while (right != 0) {
        if ((right & 0x01U) != 0) {
            result ^= left;
        }
        const Byte highBit = static_cast<Byte>(left & 0x80U);
        left = static_cast<Byte>(left << 1);
        if (highBit != 0) {
            left ^= static_cast<Byte>(0x1BU);
        }
        right = static_cast<Byte>(right >> 1);
    }
    return result;
}

Byte gfInverse(Byte value) {
    if (value == 0) {
        return 0;
    }
    for (int candidate = 1; candidate <= 255; ++candidate) {
        if (gfMultiply(value, static_cast<Byte>(candidate)) == 1) {
            return static_cast<Byte>(candidate);
        }
    }
    return 0;
}

Byte rotateLeft(Byte value, int shift) {
    return static_cast<Byte>((value << shift) | (value >> (8 - shift)));
}

std::array<Byte, 256> buildSbox() {
    std::array<Byte, 256> table{};
    for (int value = 0; value < 256; ++value) {
        const Byte inverse = gfInverse(static_cast<Byte>(value));
        table[value] = static_cast<Byte>(
            inverse ^ rotateLeft(inverse, 1) ^ rotateLeft(inverse, 2) ^
            rotateLeft(inverse, 3) ^ rotateLeft(inverse, 4) ^ 0x63U);
    }
    return table;
}

std::array<Byte, 256> buildInverseSbox(const std::array<Byte, 256>& sbox) {
    std::array<Byte, 256> table{};
    for (int value = 0; value < 256; ++value) {
        table[sbox[value]] = static_cast<Byte>(value);
    }
    return table;
}

const std::array<Byte, 256>& sboxTable() {
    static const std::array<Byte, 256> table = buildSbox();
    return table;
}

const std::array<Byte, 256>& inverseSboxTable() {
    static const std::array<Byte, 256> table = buildInverseSbox(sboxTable());
    return table;
}

void expandKey(const std::array<Byte, 16>& key, std::array<Byte, 176>& roundKeys) {
    static constexpr Byte kRcon[11] = {
        0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36};

    for (std::size_t i = 0; i < 16; ++i) {
        roundKeys[i] = key[i];
    }

    for (int word = 4; word < 44; ++word) {
        Byte temp[4] = {
            roundKeys[static_cast<std::size_t>((word - 1) * 4)],
            roundKeys[static_cast<std::size_t>((word - 1) * 4 + 1)],
            roundKeys[static_cast<std::size_t>((word - 1) * 4 + 2)],
            roundKeys[static_cast<std::size_t>((word - 1) * 4 + 3)]};

        if (word % 4 == 0) {
            const Byte rotated[4] = {temp[1], temp[2], temp[3], temp[0]};
            for (int i = 0; i < 4; ++i) {
                temp[i] = sboxTable()[rotated[i]];
            }
            temp[0] ^= kRcon[word / 4];
        }

        for (int i = 0; i < 4; ++i) {
            const std::size_t index = static_cast<std::size_t>(word * 4 + i);
            roundKeys[index] = roundKeys[index - 16] ^ temp[i];
        }
    }
}

void addRoundKey(std::array<Byte, 16>& state, const std::array<Byte, 176>& keys,
                 int round) {
    for (int i = 0; i < 16; ++i) {
        state[static_cast<std::size_t>(i)] ^=
            keys[static_cast<std::size_t>(round * 16 + i)];
    }
}

void substituteBytes(std::array<Byte, 16>& state, bool inverse) {
    const auto& table = inverse ? inverseSboxTable() : sboxTable();
    for (Byte& value : state) {
        value = table[value];
    }
}

void shiftRows(std::array<Byte, 16>& state, bool inverse) {
    std::array<Byte, 16> shifted{};
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            const int sourceColumn = inverse
                ? (column - row + 4) % 4
                : (column + row) % 4;
            shifted[static_cast<std::size_t>(row + 4 * column)] =
                state[static_cast<std::size_t>(row + 4 * sourceColumn)];
        }
    }
    state = shifted;
}

void mixColumns(std::array<Byte, 16>& state, bool inverse) {
    for (int column = 0; column < 4; ++column) {
        const std::size_t base = static_cast<std::size_t>(4 * column);
        const Byte a0 = state[base];
        const Byte a1 = state[base + 1];
        const Byte a2 = state[base + 2];
        const Byte a3 = state[base + 3];

        if (!inverse) {
            state[base] = static_cast<Byte>(
                gfMultiply(a0, 0x02) ^ gfMultiply(a1, 0x03) ^ a2 ^ a3);
            state[base + 1] = static_cast<Byte>(
                a0 ^ gfMultiply(a1, 0x02) ^ gfMultiply(a2, 0x03) ^ a3);
            state[base + 2] = static_cast<Byte>(
                a0 ^ a1 ^ gfMultiply(a2, 0x02) ^ gfMultiply(a3, 0x03));
            state[base + 3] = static_cast<Byte>(
                gfMultiply(a0, 0x03) ^ a1 ^ a2 ^ gfMultiply(a3, 0x02));
        } else {
            state[base] = static_cast<Byte>(
                gfMultiply(a0, 0x0E) ^ gfMultiply(a1, 0x0B) ^
                gfMultiply(a2, 0x0D) ^ gfMultiply(a3, 0x09));
            state[base + 1] = static_cast<Byte>(
                gfMultiply(a0, 0x09) ^ gfMultiply(a1, 0x0E) ^
                gfMultiply(a2, 0x0B) ^ gfMultiply(a3, 0x0D));
            state[base + 2] = static_cast<Byte>(
                gfMultiply(a0, 0x0D) ^ gfMultiply(a1, 0x09) ^
                gfMultiply(a2, 0x0E) ^ gfMultiply(a3, 0x0B));
            state[base + 3] = static_cast<Byte>(
                gfMultiply(a0, 0x0B) ^ gfMultiply(a1, 0x0D) ^
                gfMultiply(a2, 0x09) ^ gfMultiply(a3, 0x0E));
        }
    }
}

} // namespace

Aes128::Aes128(const Bytes& key) {
    if (key.size() != 16) {
        throw std::invalid_argument("AES-128 key must be exactly 16 bytes");
    }
    std::array<Byte, 16> keyArray{};
    std::copy(key.begin(), key.end(), keyArray.begin());
    expandKey(keyArray, roundKeys_);
}

Aes128::Aes128(const std::array<Byte, 16>& key) {
    expandKey(key, roundKeys_);
}

void Aes128::encryptBlock(const Byte input[16], Byte output[16]) const {
    std::array<Byte, 16> state{};
    std::copy(input, input + 16, state.begin());

    addRoundKey(state, roundKeys_, 0);
    for (int round = 1; round <= 9; ++round) {
        substituteBytes(state, false);
        shiftRows(state, false);
        mixColumns(state, false);
        addRoundKey(state, roundKeys_, round);
    }
    substituteBytes(state, false);
    shiftRows(state, false);
    addRoundKey(state, roundKeys_, 10);

    std::copy(state.begin(), state.end(), output);
}

void Aes128::decryptBlock(const Byte input[16], Byte output[16]) const {
    std::array<Byte, 16> state{};
    std::copy(input, input + 16, state.begin());

    addRoundKey(state, roundKeys_, 10);
    for (int round = 9; round >= 1; --round) {
        shiftRows(state, true);
        substituteBytes(state, true);
        addRoundKey(state, roundKeys_, round);
        mixColumns(state, true);
    }
    shiftRows(state, true);
    substituteBytes(state, true);
    addRoundKey(state, roundKeys_, 0);

    std::copy(state.begin(), state.end(), output);
}

Bytes Aes128::encryptBlock(const Bytes& block) const {
    if (block.size() != 16) {
        throw std::invalid_argument("AES-128 block must be exactly 16 bytes");
    }
    Bytes result(16);
    encryptBlock(block.data(), result.data());
    return result;
}

Bytes Aes128::decryptBlock(const Bytes& block) const {
    if (block.size() != 16) {
        throw std::invalid_argument("AES-128 block must be exactly 16 bytes");
    }
    Bytes result(16);
    decryptBlock(block.data(), result.data());
    return result;
}

} // namespace ntag424
