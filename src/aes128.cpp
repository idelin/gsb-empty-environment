#include "ldacs/aes128.hpp"

#include <array>
#include <cstring>

namespace ldacs {

namespace {

uint8_t rotateLeft8(uint8_t value, unsigned int bits) {
    return static_cast<uint8_t>((value << bits) | (value >> (8 - bits)));
}

// Multiplicative inverse in GF(2^8); zero maps to zero (as required by the
// AES S-box construction).
uint8_t gfInverse(uint8_t value) {
    if (value == 0) {
        return 0;
    }
    for (unsigned int candidate = 1; candidate < 256; ++candidate) {
        uint8_t product = 0;
        uint8_t a = value;
        uint8_t b = static_cast<uint8_t>(candidate);
        for (int bit = 0; bit < 8; ++bit) {
            if (b & 1u) {
                product ^= a;
            }
            uint8_t high = static_cast<uint8_t>(a & 0x80u);
            a = static_cast<uint8_t>(a << 1);
            if (high) {
                a ^= 0x1Bu;
            }
            b = static_cast<uint8_t>(b >> 1);
        }
        if (product == 1) {
            return static_cast<uint8_t>(candidate);
        }
    }
    return 0;
}

std::array<uint8_t, 256> buildSbox() {
    std::array<uint8_t, 256> sbox{};
    for (unsigned int x = 0; x < 256; ++x) {
        uint8_t inverse = gfInverse(static_cast<uint8_t>(x));
        // Affine transform of the AES S-box.
        sbox[x] = static_cast<uint8_t>(inverse ^
                                      rotateLeft8(inverse, 1) ^
                                      rotateLeft8(inverse, 2) ^
                                      rotateLeft8(inverse, 3) ^
                                      rotateLeft8(inverse, 4) ^
                                      0x63u);
    }
    return sbox;
}

const std::array<uint8_t, 256>& sboxTable() {
    static const std::array<uint8_t, 256> table = buildSbox();
    return table;
}

const std::array<uint8_t, 256>& inverseSboxTable() {
    static const std::array<uint8_t, 256> table = [] {
        std::array<uint8_t, 256> inverse{};
        const auto& sbox = sboxTable();
        for (unsigned int x = 0; x < 256; ++x) {
            inverse[sbox[x]] = static_cast<uint8_t>(x);
        }
        return inverse;
    }();
    return table;
}

const uint8_t kRcon[11] = {0x00, 0x01, 0x02, 0x04, 0x08, 0x10,
                           0x20, 0x40, 0x80, 0x1B, 0x36};

uint8_t xtime(uint8_t value) {
    return static_cast<uint8_t>((value << 1) ^ ((value & 0x80u) ? 0x1Bu : 0x00u));
}

} // namespace

uint8_t aesGfMul(uint8_t a, uint8_t b) {
    uint8_t result = 0;
    for (int bit = 0; bit < 8; ++bit) {
        if ((b & 1u) != 0) {
            result ^= a;
        }
        uint8_t high = static_cast<uint8_t>(a & 0x80u);
        a = static_cast<uint8_t>(a << 1);
        if (high != 0) {
            a ^= 0x1Bu;
        }
        b = static_cast<uint8_t>(b >> 1);
    }
    return result;
}

Aes128::Aes128(const Key16& key) {
    std::memcpy(roundKeys_, key.data(), 16);
    const auto& sbox = sboxTable();

    int generatedBytes = 16;
    int rconIndex = 1;
    uint8_t temp[4];

    while (generatedBytes < 176) {
        std::memcpy(temp, roundKeys_ + generatedBytes - 4, 4);
        if (generatedBytes % 16 == 0) {
            uint8_t rotated = temp[0];
            temp[0] = temp[1];
            temp[1] = temp[2];
            temp[2] = temp[3];
            temp[3] = rotated;
            for (int i = 0; i < 4; ++i) {
                temp[i] = sbox[temp[i]];
            }
            temp[0] ^= kRcon[rconIndex++];
        }
        for (int i = 0; i < 4; ++i) {
            roundKeys_[generatedBytes] =
                static_cast<uint8_t>(roundKeys_[generatedBytes - 16] ^ temp[i]);
            ++generatedBytes;
        }
    }
}

void Aes128::encryptBlock(const uint8_t input[16], uint8_t output[16]) const {
    const auto& sbox = sboxTable();
    uint8_t state[16];
    std::memcpy(state, input, 16);

    auto addRoundKey = [&](int round) {
        for (int i = 0; i < 16; ++i) {
            state[i] ^= roundKeys_[round * 16 + i];
        }
    };

    addRoundKey(0);

    for (int round = 1; round <= 9; ++round) {
        for (int i = 0; i < 16; ++i) {
            state[i] = sbox[state[i]];
        }

        // ShiftRows: state index is column-major (index = column*4 + row).
        uint8_t shifted[16];
        for (int column = 0; column < 4; ++column) {
            for (int row = 0; row < 4; ++row) {
                int sourceColumn = (column + row) % 4;
                shifted[column * 4 + row] = state[sourceColumn * 4 + row];
            }
        }
        std::memcpy(state, shifted, sizeof(state));

        // MixColumns.
        for (int column = 0; column < 4; ++column) {
            uint8_t* col = state + column * 4;
            uint8_t a0 = col[0];
            uint8_t a1 = col[1];
            uint8_t a2 = col[2];
            uint8_t a3 = col[3];
            uint8_t xorAll = static_cast<uint8_t>(a0 ^ a1 ^ a2 ^ a3);
            col[0] = static_cast<uint8_t>(a0 ^ xorAll ^ xtime(static_cast<uint8_t>(a0 ^ a1)));
            col[1] = static_cast<uint8_t>(a1 ^ xorAll ^ xtime(static_cast<uint8_t>(a1 ^ a2)));
            col[2] = static_cast<uint8_t>(a2 ^ xorAll ^ xtime(static_cast<uint8_t>(a2 ^ a3)));
            col[3] = static_cast<uint8_t>(a3 ^ xorAll ^ xtime(static_cast<uint8_t>(a3 ^ a0)));
        }

        addRoundKey(round);
    }

    for (int i = 0; i < 16; ++i) {
        state[i] = sbox[state[i]];
    }
    uint8_t shifted[16];
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            int sourceColumn = (column + row) % 4;
            shifted[column * 4 + row] = state[sourceColumn * 4 + row];
        }
    }
    std::memcpy(state, shifted, sizeof(state));
    addRoundKey(10);

    std::memcpy(output, state, 16);
}

void Aes128::decryptBlock(const uint8_t input[16], uint8_t output[16]) const {
    const auto& inverseSbox = inverseSboxTable();
    uint8_t state[16];
    std::memcpy(state, input, 16);

    auto addRoundKey = [&](int round) {
        for (int i = 0; i < 16; ++i) {
            state[i] ^= roundKeys_[round * 16 + i];
        }
    };

    auto inverseShiftRows = [&] {
        uint8_t shifted[16];
        for (int column = 0; column < 4; ++column) {
            for (int row = 0; row < 4; ++row) {
                int sourceColumn = (column - row + 4) % 4;
                shifted[column * 4 + row] = state[sourceColumn * 4 + row];
            }
        }
        std::memcpy(state, shifted, sizeof(state));
    };

    auto inverseMixColumns = [&] {
        for (int column = 0; column < 4; ++column) {
            uint8_t* col = state + column * 4;
            uint8_t a0 = col[0];
            uint8_t a1 = col[1];
            uint8_t a2 = col[2];
            uint8_t a3 = col[3];
            col[0] = static_cast<uint8_t>(aesGfMul(a0, 0x0e) ^ aesGfMul(a1, 0x0b) ^
                                          aesGfMul(a2, 0x0d) ^ aesGfMul(a3, 0x09));
            col[1] = static_cast<uint8_t>(aesGfMul(a0, 0x09) ^ aesGfMul(a1, 0x0e) ^
                                          aesGfMul(a2, 0x0b) ^ aesGfMul(a3, 0x0d));
            col[2] = static_cast<uint8_t>(aesGfMul(a0, 0x0d) ^ aesGfMul(a1, 0x09) ^
                                          aesGfMul(a2, 0x0e) ^ aesGfMul(a3, 0x0b));
            col[3] = static_cast<uint8_t>(aesGfMul(a0, 0x0b) ^ aesGfMul(a1, 0x0d) ^
                                          aesGfMul(a2, 0x09) ^ aesGfMul(a3, 0x0e));
        }
    };

    addRoundKey(10);

    for (int round = 9; round >= 1; --round) {
        inverseShiftRows();
        for (int i = 0; i < 16; ++i) {
            state[i] = inverseSbox[state[i]];
        }
        addRoundKey(round);
        inverseMixColumns();
    }

    inverseShiftRows();
    for (int i = 0; i < 16; ++i) {
        state[i] = inverseSbox[state[i]];
    }
    addRoundKey(0);

    std::memcpy(output, state, 16);
}

} // namespace ldacs
