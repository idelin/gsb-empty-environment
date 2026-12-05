#include "sdls/crypto.hpp"

#include <algorithm>
#include <cstring>

namespace sdls {
namespace {

using Block = std::array<std::uint8_t, kAesBlockSize>;

std::uint8_t multiplyInGaloisField(std::uint8_t a, std::uint8_t b) noexcept {
    std::uint8_t product = 0;
    for (std::uint8_t bit = 0; bit < 8; ++bit) {
        if ((b & 1U) != 0U) {
            product ^= a;
        }
        const bool high_bit = (a & 0x80U) != 0U;
        a = static_cast<std::uint8_t>(a << 1U);
        if (high_bit) {
            a ^= 0x1BU;
        }
        b = static_cast<std::uint8_t>(b >> 1U);
    }
    return product;
}

std::uint8_t multiplicativeInverse(std::uint8_t value) noexcept {
    if (value == 0) {
        return 0;
    }
    std::uint8_t result = 1;
    std::uint8_t base = value;
    unsigned int exponent = 254;
    while (exponent != 0) {
        if ((exponent & 1U) != 0U) {
            result = multiplyInGaloisField(result, base);
        }
        base = multiplyInGaloisField(base, base);
        exponent >>= 1U;
    }
    return result;
}

std::uint8_t rotateLeftByte(std::uint8_t value, unsigned int amount) noexcept {
    return static_cast<std::uint8_t>((value << amount) | (value >> (8U - amount)));
}

struct SBoxTables {
    std::array<std::uint8_t, 256> forward{};
    std::array<std::uint8_t, 256> inverse{};

    SBoxTables() {
        for (unsigned int value = 0; value < 256; ++value) {
            const std::uint8_t x = static_cast<std::uint8_t>(value);
            const std::uint8_t inv = multiplicativeInverse(x);
            const std::uint8_t transformed =
                static_cast<std::uint8_t>(inv ^ rotateLeftByte(inv, 1U) ^
                                          rotateLeftByte(inv, 2U) ^
                                          rotateLeftByte(inv, 3U) ^
                                          rotateLeftByte(inv, 4U) ^ 0x63U);
            forward[value] = transformed;
            inverse[transformed] = x;
        }
    }
};

const SBoxTables& sboxes() noexcept {
    static const SBoxTables tables;
    return tables;
}

std::uint32_t rotateWord(std::uint32_t word) noexcept {
    return (word << 8U) | (word >> 24U);
}

std::uint32_t substituteWord(std::uint32_t word) noexcept {
    const auto& table = sboxes().forward;
    return (static_cast<std::uint32_t>(table[(word >> 24U) & 0xFFU]) << 24U) |
           (static_cast<std::uint32_t>(table[(word >> 16U) & 0xFFU]) << 16U) |
           (static_cast<std::uint32_t>(table[(word >> 8U) & 0xFFU]) << 8U) |
           static_cast<std::uint32_t>(table[word & 0xFFU]);
}

void substituteBytes(std::uint8_t state[16]) noexcept {
    const auto& table = sboxes().forward;
    for (std::size_t i = 0; i < 16; ++i) {
        state[i] = table[state[i]];
    }
}

void inverseSubstituteBytes(std::uint8_t state[16]) noexcept {
    const auto& table = sboxes().inverse;
    for (std::size_t i = 0; i < 16; ++i) {
        state[i] = table[state[i]];
    }
}

void shiftRows(std::uint8_t state[16]) noexcept {
    const Block copy = {state[0],  state[1],  state[2],  state[3],
                        state[4],  state[5],  state[6],  state[7],
                        state[8],  state[9],  state[10], state[11],
                        state[12], state[13], state[14], state[15]};
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            state[row + 4 * column] = copy[row + 4 * ((column + row) % 4)];
        }
    }
}

void inverseShiftRows(std::uint8_t state[16]) noexcept {
    const Block copy = {state[0],  state[1],  state[2],  state[3],
                        state[4],  state[5],  state[6],  state[7],
                        state[8],  state[9],  state[10], state[11],
                        state[12], state[13], state[14], state[15]};
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            state[row + 4 * column] = copy[row + 4 * ((column + 4 - row) % 4)];
        }
    }
}

std::uint8_t xtime(std::uint8_t value) noexcept {
    return static_cast<std::uint8_t>(
        (static_cast<unsigned int>(value) << 1U) ^
        ((value & 0x80U) != 0U ? 0x1BU : 0U));
}

void mixColumns(std::uint8_t state[16]) noexcept {
    for (std::size_t column = 0; column < 4; ++column) {
        std::uint8_t* c = state + 4 * column;
        const std::uint8_t a0 = c[0];
        const std::uint8_t a1 = c[1];
        const std::uint8_t a2 = c[2];
        const std::uint8_t a3 = c[3];
        c[0] = static_cast<std::uint8_t>(xtime(a0) ^ xtime(a1) ^ a1 ^ a2 ^ a3);
        c[1] = static_cast<std::uint8_t>(a0 ^ xtime(a1) ^ xtime(a2) ^ a2 ^ a3);
        c[2] = static_cast<std::uint8_t>(a0 ^ a1 ^ xtime(a2) ^ xtime(a3) ^ a3);
        c[3] = static_cast<std::uint8_t>(xtime(a0) ^ a0 ^ a1 ^ a2 ^ xtime(a3));
    }
}

void inverseMixColumns(std::uint8_t state[16]) noexcept {
    for (std::size_t column = 0; column < 4; ++column) {
        std::uint8_t* c = state + 4 * column;
        const std::uint8_t a0 = c[0];
        const std::uint8_t a1 = c[1];
        const std::uint8_t a2 = c[2];
        const std::uint8_t a3 = c[3];
        c[0] = static_cast<std::uint8_t>(multiplyInGaloisField(a0, 0x0EU) ^
                                         multiplyInGaloisField(a1, 0x0BU) ^
                                         multiplyInGaloisField(a2, 0x0DU) ^
                                         multiplyInGaloisField(a3, 0x09U));
        c[1] = static_cast<std::uint8_t>(multiplyInGaloisField(a0, 0x09U) ^
                                         multiplyInGaloisField(a1, 0x0EU) ^
                                         multiplyInGaloisField(a2, 0x0BU) ^
                                         multiplyInGaloisField(a3, 0x0DU));
        c[2] = static_cast<std::uint8_t>(multiplyInGaloisField(a0, 0x0DU) ^
                                         multiplyInGaloisField(a1, 0x09U) ^
                                         multiplyInGaloisField(a2, 0x0EU) ^
                                         multiplyInGaloisField(a3, 0x0BU));
        c[3] = static_cast<std::uint8_t>(multiplyInGaloisField(a0, 0x0BU) ^
                                         multiplyInGaloisField(a1, 0x0DU) ^
                                         multiplyInGaloisField(a2, 0x09U) ^
                                         multiplyInGaloisField(a3, 0x0EU));
    }
}

void addRoundKey(std::uint8_t state[16], const std::uint32_t* words, std::size_t round) noexcept {
    for (std::size_t column = 0; column < 4; ++column) {
        const std::uint32_t word = words[4 * round + column];
        state[4 * column] ^= static_cast<std::uint8_t>(word >> 24U);
        state[4 * column + 1] ^= static_cast<std::uint8_t>(word >> 16U);
        state[4 * column + 2] ^= static_cast<std::uint8_t>(word >> 8U);
        state[4 * column + 3] ^= static_cast<std::uint8_t>(word);
    }
}

} // namespace

void secureZero(void* data, std::size_t size) noexcept {
    volatile std::uint8_t* bytes = static_cast<volatile std::uint8_t*>(data);
    while (size > 0) {
        *bytes++ = 0;
        --size;
    }
}

bool constantTimeEqual(const void* lhs, const void* rhs, std::size_t size) noexcept {
    const std::uint8_t* a = static_cast<const std::uint8_t*>(lhs);
    const std::uint8_t* b = static_cast<const std::uint8_t*>(rhs);
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < size; ++i) {
        difference |= static_cast<std::uint8_t>(a[i] ^ b[i]);
    }
    return difference == 0;
}

Aes128::Aes128(const Aes128Key& key) {
    setKey(key);
}

Aes128::~Aes128() {
    clear();
}

void Aes128::setKey(const Aes128Key& key) {
    clear();
    static constexpr std::uint8_t round_constants[11] = {
        0x00U, 0x01U, 0x02U, 0x04U, 0x08U, 0x10U,
        0x20U, 0x40U, 0x80U, 0x1BU, 0x36U};

    for (std::size_t i = 0; i < 4; ++i) {
        round_keys_[i] = (static_cast<std::uint32_t>(key[4 * i]) << 24U) |
                         (static_cast<std::uint32_t>(key[4 * i + 1]) << 16U) |
                         (static_cast<std::uint32_t>(key[4 * i + 2]) << 8U) |
                         static_cast<std::uint32_t>(key[4 * i + 3]);
    }
    for (std::size_t i = 4; i < round_keys_.size(); ++i) {
        std::uint32_t temporary = round_keys_[i - 1];
        if ((i % 4) == 0) {
            temporary = substituteWord(rotateWord(temporary)) ^
                        (static_cast<std::uint32_t>(round_constants[i / 4]) << 24U);
        }
        round_keys_[i] = round_keys_[i - 4] ^ temporary;
    }
    has_key_ = true;
}

void Aes128::encryptBlock(const std::uint8_t input[16], std::uint8_t output[16]) const {
    if (!has_key_) {
        std::memset(output, 0, kAesBlockSize);
        return;
    }
    Block state{};
    std::copy(input, input + 16, state.begin());
    addRoundKey(state.data(), round_keys_.data(), 0);
    for (std::size_t round = 1; round < 10; ++round) {
        substituteBytes(state.data());
        shiftRows(state.data());
        mixColumns(state.data());
        addRoundKey(state.data(), round_keys_.data(), round);
    }
    substituteBytes(state.data());
    shiftRows(state.data());
    addRoundKey(state.data(), round_keys_.data(), 10);
    std::copy(state.begin(), state.end(), output);
    secureZero(state.data(), state.size());
}

void Aes128::decryptBlock(const std::uint8_t input[16], std::uint8_t output[16]) const {
    if (!has_key_) {
        std::memset(output, 0, kAesBlockSize);
        return;
    }
    Block state{};
    std::copy(input, input + 16, state.begin());
    addRoundKey(state.data(), round_keys_.data(), 10);
    for (std::size_t round = 9; round > 0; --round) {
        inverseShiftRows(state.data());
        inverseSubstituteBytes(state.data());
        addRoundKey(state.data(), round_keys_.data(), round);
        inverseMixColumns(state.data());
    }
    inverseShiftRows(state.data());
    inverseSubstituteBytes(state.data());
    addRoundKey(state.data(), round_keys_.data(), 0);
    std::copy(state.begin(), state.end(), output);
    secureZero(state.data(), state.size());
}

void Aes128::clear() noexcept {
    secureZero(round_keys_.data(), round_keys_.size() * sizeof(std::uint32_t));
    has_key_ = false;
}

} // namespace sdls
