#include "mioty/aes128.hpp"
#include "mioty/detail/aes_tables.hpp"

namespace mioty {

namespace {

std::uint8_t gmul(std::uint8_t a, std::uint8_t b) {
    std::uint8_t result = 0;
    for (int bit = 0; bit < 8; ++bit) {
        if ((b & 1u) != 0) result = static_cast<std::uint8_t>(result ^ a);
        const std::uint8_t high = static_cast<std::uint8_t>(a & 0x80u);
        a = static_cast<std::uint8_t>((a << 1) & 0xFFu);
        if (high != 0) a = static_cast<std::uint8_t>(a ^ 0x1Bu);
        b = static_cast<std::uint8_t>(b >> 1);
    }
    return result;
}

void addRoundKey(std::uint8_t state[16],
                 const std::array<std::uint8_t, AES_BLOCK_SIZE>& roundKey) {
    for (int i = 0; i < 16; ++i) state[i] = static_cast<std::uint8_t>(state[i] ^ roundKey[i]);
}

void subBytes(std::uint8_t state[16]) {
    for (int i = 0; i < 16; ++i) state[i] = detail::AES_SBOX[state[i]];
}

void invSubBytes(std::uint8_t state[16]) {
    for (int i = 0; i < 16; ++i) state[i] = detail::AES_INV_SBOX[state[i]];
}

void shiftRows(std::uint8_t state[16]) {
    std::uint8_t tmp[16];
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            tmp[row + 4 * col] = state[row + 4 * ((col + row) & 3)];
        }
    }
    for (int i = 0; i < 16; ++i) state[i] = tmp[i];
}

void invShiftRows(std::uint8_t state[16]) {
    std::uint8_t tmp[16];
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            int sourceCol = (col - row + 4) & 3;
            tmp[row + 4 * col] = state[row + 4 * sourceCol];
        }
    }
    for (int i = 0; i < 16; ++i) state[i] = tmp[i];
}

void mixColumns(std::uint8_t state[16]) {
    for (int col = 0; col < 4; ++col) {
        std::uint8_t* a = state + 4 * col;
        const std::uint8_t a0 = a[0];
        const std::uint8_t a1 = a[1];
        const std::uint8_t a2 = a[2];
        const std::uint8_t a3 = a[3];
        a[0] = static_cast<std::uint8_t>(gmul(a0, 0x02) ^ gmul(a1, 0x03) ^
                                         gmul(a2, 0x01) ^ gmul(a3, 0x01));
        a[1] = static_cast<std::uint8_t>(gmul(a0, 0x01) ^ gmul(a1, 0x02) ^
                                         gmul(a2, 0x03) ^ gmul(a3, 0x01));
        a[2] = static_cast<std::uint8_t>(gmul(a0, 0x01) ^ gmul(a1, 0x01) ^
                                         gmul(a2, 0x02) ^ gmul(a3, 0x03));
        a[3] = static_cast<std::uint8_t>(gmul(a0, 0x03) ^ gmul(a1, 0x01) ^
                                         gmul(a2, 0x01) ^ gmul(a3, 0x02));
    }
}

void invMixColumns(std::uint8_t state[16]) {
    for (int col = 0; col < 4; ++col) {
        std::uint8_t* a = state + 4 * col;
        const std::uint8_t a0 = a[0];
        const std::uint8_t a1 = a[1];
        const std::uint8_t a2 = a[2];
        const std::uint8_t a3 = a[3];
        a[0] = static_cast<std::uint8_t>(gmul(a0, 0x0e) ^ gmul(a1, 0x0b) ^
                                         gmul(a2, 0x0d) ^ gmul(a3, 0x09));
        a[1] = static_cast<std::uint8_t>(gmul(a0, 0x09) ^ gmul(a1, 0x0e) ^
                                         gmul(a2, 0x0b) ^ gmul(a3, 0x0d));
        a[2] = static_cast<std::uint8_t>(gmul(a0, 0x0d) ^ gmul(a1, 0x09) ^
                                         gmul(a2, 0x0e) ^ gmul(a3, 0x0b));
        a[3] = static_cast<std::uint8_t>(gmul(a0, 0x0b) ^ gmul(a1, 0x0d) ^
                                         gmul(a2, 0x09) ^ gmul(a3, 0x0e));
    }
}

} // namespace

Aes128::Aes128(const Bytes& key) {
    setKey(key);
}

Aes128::Aes128(const std::array<std::uint8_t, AES_KEY_SIZE>& key) {
    setKey(key);
}

Error Aes128::setKey(const Bytes& key) {
    if (key.size() != AES_KEY_SIZE) return Error::BadKeyLength;
    std::array<std::uint8_t, AES_KEY_SIZE> raw{};
    for (std::size_t i = 0; i < AES_KEY_SIZE; ++i) raw[i] = key[i];
    return setKey(raw);
}

Error Aes128::setKey(const std::array<std::uint8_t, AES_KEY_SIZE>& key) {
    static const std::uint8_t kRcon[11] = {
        0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36};

    std::array<std::uint8_t, 176> expanded{};
    for (int i = 0; i < 16; ++i) expanded[i] = key[i];

    for (int word = 4; word < 44; ++word) {
        std::uint8_t temp[4] = {expanded[4 * (word - 1) + 0],
                                expanded[4 * (word - 1) + 1],
                                expanded[4 * (word - 1) + 2],
                                expanded[4 * (word - 1) + 3]};
        if (word % 4 == 0) {
            const std::uint8_t rotated0 = temp[1];
            const std::uint8_t rotated1 = temp[2];
            const std::uint8_t rotated2 = temp[3];
            const std::uint8_t rotated3 = temp[0];
            temp[0] = static_cast<std::uint8_t>(detail::AES_SBOX[rotated0] ^ kRcon[word / 4]);
            temp[1] = detail::AES_SBOX[rotated1];
            temp[2] = detail::AES_SBOX[rotated2];
            temp[3] = detail::AES_SBOX[rotated3];
        }
        for (int byte = 0; byte < 4; ++byte) {
            expanded[4 * word + byte] =
                static_cast<std::uint8_t>(expanded[4 * (word - 4) + byte] ^ temp[byte]);
        }
    }

    for (int round = 0; round <= 10; ++round) {
        for (int i = 0; i < 16; ++i) {
            roundKeys_[round][i] = expanded[16 * round + i];
        }
    }
    keyLoaded_ = true;
    return Error::Ok;
}

void Aes128::encryptBlock(const std::uint8_t* input, std::uint8_t* output) const {
    std::uint8_t state[16];
    for (int i = 0; i < 16; ++i) state[i] = input[i];

    addRoundKey(state, roundKeys_[0]);
    for (int round = 1; round <= 9; ++round) {
        subBytes(state);
        shiftRows(state);
        mixColumns(state);
        addRoundKey(state, roundKeys_[round]);
    }
    subBytes(state);
    shiftRows(state);
    addRoundKey(state, roundKeys_[10]);

    for (int i = 0; i < 16; ++i) output[i] = state[i];
}

void Aes128::decryptBlock(const std::uint8_t* input, std::uint8_t* output) const {
    std::uint8_t state[16];
    for (int i = 0; i < 16; ++i) state[i] = input[i];

    addRoundKey(state, roundKeys_[10]);
    for (int round = 9; round >= 1; --round) {
        invShiftRows(state);
        invSubBytes(state);
        addRoundKey(state, roundKeys_[round]);
        invMixColumns(state);
    }
    invShiftRows(state);
    invSubBytes(state);
    addRoundKey(state, roundKeys_[0]);

    for (int i = 0; i < 16; ++i) output[i] = state[i];
}

std::array<std::uint8_t, AES_BLOCK_SIZE>
Aes128::encryptBlock(const std::array<std::uint8_t, AES_BLOCK_SIZE>& block) const {
    std::array<std::uint8_t, AES_BLOCK_SIZE> out{};
    encryptBlock(block.data(), out.data());
    return out;
}

std::array<std::uint8_t, AES_BLOCK_SIZE>
Aes128::decryptBlock(const std::array<std::uint8_t, AES_BLOCK_SIZE>& block) const {
    std::array<std::uint8_t, AES_BLOCK_SIZE> out{};
    decryptBlock(block.data(), out.data());
    return out;
}

} // namespace mioty
