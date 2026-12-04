#include "isa100/aes128.hpp"

namespace isa100 {

namespace {

constexpr Byte kSBox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

constexpr Byte kRoundCon[10] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};

constexpr Byte xtime(Byte value) {
    return static_cast<Byte>((value << 1) ^ ((value & 0x80u) != 0 ? 0x1Bu : 0x00u));
}

constexpr Byte gmul(Byte left, Byte right) {
    Byte result = 0;
    Byte operand = left;
    for (int bit = 0; bit < 8; ++bit) {
        if ((right & (1u << bit)) != 0) {
            result = static_cast<Byte>(result ^ operand);
        }
        operand = xtime(operand);
    }
    return result;
}

} // namespace

void Aes128::set_key(const Byte key[kAes128KeyBytes]) {
    for (std::size_t i = 0; i < kAes128KeyBytes; ++i) {
        round_keys_[i] = key[i];
    }

    // Expand 4 key words per round; word index 4..43 are generated.
    for (int word = 4; word < 44; ++word) {
        Byte temp[4] = {
            round_keys_[static_cast<std::size_t>(word - 1) * 4 + 0],
            round_keys_[static_cast<std::size_t>(word - 1) * 4 + 1],
            round_keys_[static_cast<std::size_t>(word - 1) * 4 + 2],
            round_keys_[static_cast<std::size_t>(word - 1) * 4 + 3],
        };

        if (word % 4 == 0) {
            const Byte rotated = temp[0];
            temp[0] = temp[1];
            temp[1] = temp[2];
            temp[2] = temp[3];
            temp[3] = rotated;
            for (Byte& byte : temp) {
                byte = kSBox[byte];
            }
            temp[0] = static_cast<Byte>(temp[0] ^ kRoundCon[word / 4 - 1]);
        }

        for (int byte = 0; byte < 4; ++byte) {
            round_keys_[static_cast<std::size_t>(word) * 4 + byte] =
                static_cast<Byte>(round_keys_[static_cast<std::size_t>(word - 4) * 4 + byte] ^
                                 temp[byte]);
        }
    }
}

void Aes128::encrypt_block(const Byte input[kAesBlockBytes], Byte output[kAesBlockBytes]) const {
    // State is column-major: state[row][col] = input[4*col + row].
    Byte state[4][4];
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            state[row][col] = input[col * 4 + row];
        }
    }

    auto add_round_key = [&](int round) {
        for (int col = 0; col < 4; ++col) {
            for (int row = 0; row < 4; ++row) {
                state[row][col] = static_cast<Byte>(
                    state[row][col] ^ round_keys_[static_cast<std::size_t>(round) * 16 + col * 4 + row]);
            }
        }
    };

    add_round_key(0);

    for (int round = 1; round <= 10; ++round) {
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                state[row][col] = kSBox[state[row][col]];
            }
        }

        Byte shifted[4][4];
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                shifted[row][col] = state[row][(col + row) % 4];
            }
        }
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                state[row][col] = shifted[row][col];
            }
        }

        if (round < 10) {
            Byte mixed[4][4];
            for (int col = 0; col < 4; ++col) {
                const Byte s0 = state[0][col];
                const Byte s1 = state[1][col];
                const Byte s2 = state[2][col];
                const Byte s3 = state[3][col];
                mixed[0][col] = static_cast<Byte>(gmul(s0, 0x02) ^ gmul(s1, 0x03) ^ s2 ^ s3);
                mixed[1][col] = static_cast<Byte>(s0 ^ gmul(s1, 0x02) ^ gmul(s2, 0x03) ^ s3);
                mixed[2][col] = static_cast<Byte>(s0 ^ s1 ^ gmul(s2, 0x02) ^ gmul(s3, 0x03));
                mixed[3][col] = static_cast<Byte>(gmul(s0, 0x03) ^ s1 ^ s2 ^ gmul(s3, 0x02));
            }
            for (int row = 0; row < 4; ++row) {
                for (int col = 0; col < 4; ++col) {
                    state[row][col] = mixed[row][col];
                }
            }
        }

        add_round_key(round);
    }

    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            output[col * 4 + row] = state[row][col];
        }
    }
}

std::array<Byte, kAesBlockBytes> Aes128::encrypt_block(
    const std::array<Byte, kAesBlockBytes>& input) const {
    std::array<Byte, kAesBlockBytes> output{};
    encrypt_block(input.data(), output.data());
    return output;
}

std::array<Byte, kAesBlockBytes> aes128_encrypt_block(
    const std::array<Byte, kAes128KeyBytes>& key,
    const std::array<Byte, kAesBlockBytes>& block) {
    return Aes128(key).encrypt_block(block);
}

} // namespace isa100
