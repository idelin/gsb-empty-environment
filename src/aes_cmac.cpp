#include "ble_smp/aes_cmac.hpp"

#include <cstring>

namespace ble_smp {
namespace {

std::uint8_t multiplyByTwo(std::uint8_t value) {
    const std::uint8_t shifted = static_cast<std::uint8_t>(value << 1);
    return (value & 0x80U) != 0 ? static_cast<std::uint8_t>(shifted ^ 0x1BU) : shifted;
}

std::uint8_t fieldMultiply(std::uint8_t left, std::uint8_t right) {
    std::uint8_t result = 0;
    while (right != 0) {
        if ((right & 1U) != 0) {
            result ^= left;
        }
        left = multiplyByTwo(left);
        right = static_cast<std::uint8_t>(right >> 1);
    }
    return result;
}

std::uint8_t aesSubstitute(std::uint8_t value) {
    std::uint8_t inverse = 0;
    if (value != 0) {
        for (std::uint16_t candidate = 1; candidate <= 255; ++candidate) {
            if (fieldMultiply(value, static_cast<std::uint8_t>(candidate)) == 1) {
                inverse = static_cast<std::uint8_t>(candidate);
                break;
            }
        }
    }

    std::uint8_t result = inverse;
    result ^= static_cast<std::uint8_t>((inverse << 1) | (inverse >> 7));
    result ^= static_cast<std::uint8_t>((inverse << 2) | (inverse >> 6));
    result ^= static_cast<std::uint8_t>((inverse << 3) | (inverse >> 5));
    result ^= static_cast<std::uint8_t>((inverse << 4) | (inverse >> 4));
    result ^= 0x63U;
    return result;
}

void expandKey(const Bytes16 &key, std::uint8_t roundKeys[11][16]) {
    std::uint8_t words[44][4];
    std::memcpy(words[0], key.data(), 16);

    static const std::uint8_t rcon[10] = {
        0x01U, 0x02U, 0x04U, 0x08U, 0x10U,
        0x20U, 0x40U, 0x80U, 0x1BU, 0x36U
    };

    for (std::size_t word = 4; word < 44; ++word) {
        std::uint8_t temp[4] = {
            words[word - 1][0], words[word - 1][1],
            words[word - 1][2], words[word - 1][3]
        };

        if (word % 4 == 0) {
            const std::uint8_t rotated[4] = {temp[1], temp[2], temp[3], temp[0]};
            for (std::size_t index = 0; index < 4; ++index) {
                temp[index] = aesSubstitute(rotated[index]);
            }
            temp[0] ^= rcon[word / 4 - 1];
        }

        for (std::size_t index = 0; index < 4; ++index) {
            words[word][index] = static_cast<std::uint8_t>(words[word - 4][index] ^ temp[index]);
        }
    }

    for (std::size_t round = 0; round < 11; ++round) {
        for (std::size_t word = 0; word < 4; ++word) {
            std::memcpy(roundKeys[round] + word * 4, words[round * 4 + word], 4);
        }
    }
}

void addRoundKey(std::uint8_t state[4][4], const std::uint8_t roundKey[16]) {
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            state[row][column] ^= roundKey[column * 4 + row];
        }
    }
}

void substituteBytes(std::uint8_t state[4][4]) {
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            state[row][column] = aesSubstitute(state[row][column]);
        }
    }
}

void shiftRows(std::uint8_t state[4][4]) {
    std::uint8_t previous[4][4];
    std::memcpy(previous, state, sizeof(previous));
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            state[row][column] = previous[row][(column + row) % 4];
        }
    }
}

void mixColumns(std::uint8_t state[4][4]) {
    for (std::size_t column = 0; column < 4; ++column) {
        const std::uint8_t a0 = state[0][column];
        const std::uint8_t a1 = state[1][column];
        const std::uint8_t a2 = state[2][column];
        const std::uint8_t a3 = state[3][column];

        state[0][column] = static_cast<std::uint8_t>(
            multiplyByTwo(a0) ^ (multiplyByTwo(a1) ^ a1) ^ a2 ^ a3);
        state[1][column] = static_cast<std::uint8_t>(
            a0 ^ multiplyByTwo(a1) ^ (multiplyByTwo(a2) ^ a2) ^ a3);
        state[2][column] = static_cast<std::uint8_t>(
            a0 ^ a1 ^ multiplyByTwo(a2) ^ (multiplyByTwo(a3) ^ a3));
        state[3][column] = static_cast<std::uint8_t>(
            (multiplyByTwo(a0) ^ a0) ^ a1 ^ a2 ^ multiplyByTwo(a3));
    }
}

void shiftLeft128(const Bytes16 &input, Bytes16 &output, bool &overflow) {
    std::uint8_t carry = 0;
    overflow = false;
    for (int index = 15; index >= 0; --index) {
        const std::uint8_t highBit = static_cast<std::uint8_t>(input[index] >> 7);
        output[index] = static_cast<std::uint8_t>((input[index] << 1) | carry);
        carry = highBit;
    }
    overflow = carry != 0;
}

void xorBlock(Bytes16 &state, const Bytes16 &block) {
    for (std::size_t index = 0; index < 16; ++index) {
        state[index] ^= block[index];
    }
}

} // namespace

bool aes128EncryptBlock(const Bytes16 &key, const Bytes16 &block, Bytes16 &ciphertext) {
    std::uint8_t roundKeys[11][16];
    expandKey(key, roundKeys);

    std::uint8_t state[4][4];
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            state[row][column] = block[column * 4 + row];
        }
    }

    addRoundKey(state, roundKeys[0]);
    for (std::size_t round = 1; round <= 9; ++round) {
        substituteBytes(state);
        shiftRows(state);
        mixColumns(state);
        addRoundKey(state, roundKeys[round]);
    }
    substituteBytes(state);
    shiftRows(state);
    addRoundKey(state, roundKeys[10]);

    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            ciphertext[column * 4 + row] = state[row][column];
        }
    }
    return true;
}

bool aesCmac(const Bytes16 &key, const std::uint8_t *message, std::size_t messageLength,
             Bytes16 &mac) {
    if (message == nullptr && messageLength != 0) {
        return false;
    }

    Bytes16 zeroBlock{};
    Bytes16 previous{};
    Bytes16 subkeyOne{};
    Bytes16 subkeyTwo{};
    bool overflow = false;

    if (!aes128EncryptBlock(key, zeroBlock, previous)) {
        return false;
    }

    shiftLeft128(previous, subkeyOne, overflow);
    if (overflow) {
        subkeyOne[15] ^= 0x87U;
    }
    shiftLeft128(subkeyOne, subkeyTwo, overflow);
    if (overflow) {
        subkeyTwo[15] ^= 0x87U;
    }

    mac.fill(0);
    const std::size_t completeBlocks = messageLength / 16;
    const std::size_t remainder = messageLength % 16;

    if (messageLength == 0) {
        Bytes16 finalBlock{};
        finalBlock[0] = 0x80U;
        xorBlock(finalBlock, subkeyTwo);
        Bytes16 input = mac;
        xorBlock(input, finalBlock);
        return aes128EncryptBlock(key, input, mac);
    }

    if (remainder == 0) {
        for (std::size_t blockIndex = 0; blockIndex < completeBlocks; ++blockIndex) {
            Bytes16 block{};
            std::memcpy(block.data(), message + blockIndex * 16, 16);
            if (blockIndex == completeBlocks - 1) {
                xorBlock(block, subkeyOne);
            }
            Bytes16 input = mac;
            xorBlock(input, block);
            if (!aes128EncryptBlock(key, input, mac)) {
                return false;
            }
        }
        return true;
    }

    for (std::size_t blockIndex = 0; blockIndex < completeBlocks; ++blockIndex) {
        Bytes16 block{};
        std::memcpy(block.data(), message + blockIndex * 16, 16);
        Bytes16 input = mac;
        xorBlock(input, block);
        if (!aes128EncryptBlock(key, input, mac)) {
            return false;
        }
    }

    Bytes16 finalBlock{};
    std::memcpy(finalBlock.data(), message + completeBlocks * 16, remainder);
    finalBlock[remainder] = 0x80U;
    xorBlock(finalBlock, subkeyTwo);

    Bytes16 input = mac;
    xorBlock(input, finalBlock);
    return aes128EncryptBlock(key, input, mac);
}

} // namespace ble_smp
