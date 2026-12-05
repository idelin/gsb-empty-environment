#include "rplsec/crypto.hpp"

#include <algorithm>

namespace {

constexpr std::uint8_t xtime(std::uint8_t value) noexcept {
    return static_cast<std::uint8_t>((value << 1U) ^
                                     ((value & 0x80U) != 0U ? 0x1BU : 0U));
}

constexpr std::uint8_t gfMultiply(std::uint8_t lhs,
                                  std::uint8_t rhs) noexcept {
    std::uint8_t result = 0;
    std::uint8_t a = lhs;
    std::uint8_t b = rhs;
    for (unsigned int i = 0; i < 8U; ++i) {
        if ((b & 1U) != 0U) {
            result = static_cast<std::uint8_t>(result ^ a);
        }
        a = xtime(a);
        b = static_cast<std::uint8_t>(b >> 1U);
    }
    return result;
}

constexpr std::uint8_t rotateByteLeft(std::uint8_t value,
                                      unsigned int amount) noexcept {
    return static_cast<std::uint8_t>((value << amount) |
                                     (value >> (8U - amount)));
}

constexpr std::array<std::uint8_t, 256> makeSbox() noexcept {
    std::array<std::uint8_t, 256> table{};
    for (unsigned int value = 0; value < 256U; ++value) {
        std::uint8_t inverse = 0;
        if (value != 0U) {
            // Raise value to 254 in GF(2^8), i.e. its multiplicative inverse.
            std::uint8_t base = static_cast<std::uint8_t>(value);
            std::uint8_t accumulator = 1;
            unsigned int exponent = 254U;
            while (exponent != 0U) {
                if ((exponent & 1U) != 0U) {
                    accumulator = gfMultiply(accumulator, base);
                }
                base = gfMultiply(base, base);
                exponent >>= 1U;
            }
            inverse = accumulator;
        }
        table[value] = static_cast<std::uint8_t>(
            inverse ^ rotateByteLeft(inverse, 1U) ^
            rotateByteLeft(inverse, 2U) ^ rotateByteLeft(inverse, 3U) ^
            rotateByteLeft(inverse, 4U) ^ 0x63U);
    }
    return table;
}

constexpr std::array<std::uint8_t, 256> kSbox = makeSbox();

constexpr std::array<std::uint8_t, 10> kRoundConstant = {
    0x01U, 0x02U, 0x04U, 0x08U, 0x10U,
    0x20U, 0x40U, 0x80U, 0x1BU, 0x36U};

std::uint32_t loadWord(const std::uint8_t* input) noexcept {
    return (static_cast<std::uint32_t>(input[0]) << 24U) |
           (static_cast<std::uint32_t>(input[1]) << 16U) |
           (static_cast<std::uint32_t>(input[2]) << 8U) |
           static_cast<std::uint32_t>(input[3]);
}

std::uint32_t subWord(std::uint32_t word) noexcept {
    return (static_cast<std::uint32_t>(kSbox[(word >> 24U) & 0xFFU])
            << 24U) |
           (static_cast<std::uint32_t>(kSbox[(word >> 16U) & 0xFFU])
            << 16U) |
           (static_cast<std::uint32_t>(kSbox[(word >> 8U) & 0xFFU])
            << 8U) |
           static_cast<std::uint32_t>(kSbox[word & 0xFFU]);
}

std::uint32_t rotateWord(std::uint32_t word) noexcept {
    return (word << 8U) | (word >> 24U);
}

void addRoundKey(std::array<std::uint8_t, 16>& state,
                 const std::array<std::uint32_t, 44>& roundKeys,
                 unsigned int round) noexcept {
    for (unsigned int column = 0; column < 4U; ++column) {
        const std::uint32_t word = roundKeys[round * 4U + column];
        state[column * 4U] = static_cast<std::uint8_t>(
            state[column * 4U] ^ (word >> 24U));
        state[column * 4U + 1U] = static_cast<std::uint8_t>(
            state[column * 4U + 1U] ^ (word >> 16U));
        state[column * 4U + 2U] = static_cast<std::uint8_t>(
            state[column * 4U + 2U] ^ (word >> 8U));
        state[column * 4U + 3U] = static_cast<std::uint8_t>(
            state[column * 4U + 3U] ^ word);
    }
}

void subBytes(std::array<std::uint8_t, 16>& state) noexcept {
    for (std::uint8_t& value : state) {
        value = kSbox[value];
    }
}

void shiftRows(std::array<std::uint8_t, 16>& state) noexcept {
    for (unsigned int row = 1U; row < 4U; ++row) {
        std::array<std::uint8_t, 4> rowBytes{};
        for (unsigned int column = 0; column < 4U; ++column) {
            rowBytes[column] =
                state[row + 4U * ((column + row) % 4U)];
        }
        for (unsigned int column = 0; column < 4U; ++column) {
            state[row + 4U * column] = rowBytes[column];
        }
    }
}

void mixColumns(std::array<std::uint8_t, 16>& state) noexcept {
    for (unsigned int column = 0; column < 4U; ++column) {
        const std::uint8_t a0 = state[column * 4U];
        const std::uint8_t a1 = state[column * 4U + 1U];
        const std::uint8_t a2 = state[column * 4U + 2U];
        const std::uint8_t a3 = state[column * 4U + 3U];
        const std::uint8_t all = static_cast<std::uint8_t>(a0 ^ a1 ^ a2 ^ a3);

        state[column * 4U] = static_cast<std::uint8_t>(
            a0 ^ all ^ xtime(static_cast<std::uint8_t>(a0 ^ a1)));
        state[column * 4U + 1U] = static_cast<std::uint8_t>(
            a1 ^ all ^ xtime(static_cast<std::uint8_t>(a1 ^ a2)));
        state[column * 4U + 2U] = static_cast<std::uint8_t>(
            a2 ^ all ^ xtime(static_cast<std::uint8_t>(a2 ^ a3)));
        state[column * 4U + 3U] = static_cast<std::uint8_t>(
            a3 ^ all ^ xtime(static_cast<std::uint8_t>(a3 ^ a0)));
    }
}

} // namespace

namespace rplsec {

Aes128::Aes128(const Aes128Key& key) {
    std::uint32_t temp = 0;
    for (unsigned int wordIndex = 0; wordIndex < 4U; ++wordIndex) {
        roundKeys_[wordIndex] = loadWord(key.data() + wordIndex * 4U);
    }

    for (unsigned int wordIndex = 4U; wordIndex < 44U; ++wordIndex) {
        temp = roundKeys_[wordIndex - 1U];
        if ((wordIndex % 4U) == 0U) {
            temp = subWord(rotateWord(temp)) ^
                   static_cast<std::uint32_t>(
                       kRoundConstant[wordIndex / 4U - 1U]) << 24U;
        }
        roundKeys_[wordIndex] = roundKeys_[wordIndex - 4U] ^ temp;
    }
}

void Aes128::encryptBlock(const std::uint8_t input[kBlockSize],
                          std::uint8_t output[kBlockSize]) const noexcept {
    std::array<std::uint8_t, 16> state{};
    std::copy(input, input + kBlockSize, state.begin());

    addRoundKey(state, roundKeys_, 0U);
    for (unsigned int round = 1U; round < 10U; ++round) {
        subBytes(state);
        shiftRows(state);
        mixColumns(state);
        addRoundKey(state, roundKeys_, round);
    }
    subBytes(state);
    shiftRows(state);
    addRoundKey(state, roundKeys_, 10U);

    std::copy(state.begin(), state.end(), output);
}

bool constantTimeEqual(const std::uint8_t* lhs, const std::uint8_t* rhs,
                       std::size_t length) noexcept {
    if (lhs == nullptr || rhs == nullptr) {
        return length == 0U;
    }
    std::uint8_t difference = 0;
    for (std::size_t index = 0; index < length; ++index) {
        difference = static_cast<std::uint8_t>(
            difference | static_cast<std::uint8_t>(lhs[index] ^ rhs[index]));
    }
    return difference == 0U;
}

} // namespace rplsec
