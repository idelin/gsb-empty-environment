#include "scion_epic/crypto.hpp"

#include <cstring>
#include <stdexcept>

namespace scion_epic {
namespace {

constexpr std::uint8_t kSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b,
    0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
    0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26,
    0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2,
    0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
    0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed,
    0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f,
    0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
    0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec,
    0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14,
    0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
    0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d,
    0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f,
    0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
    0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11,
    0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f,
    0xb0, 0x54, 0xbb, 0x16,
};

constexpr std::uint8_t kRcon[10] = {0x01, 0x02, 0x04, 0x08, 0x10,
                                    0x20, 0x40, 0x80, 0x1b, 0x36};

inline std::uint8_t xtime(std::uint8_t value) {
    return static_cast<std::uint8_t>((value << 1U) ^
                                     ((value >> 7U) * 0x1bU));
}

void sub_bytes(std::uint8_t state[16]) {
    for (std::size_t i = 0; i < 16; ++i) {
        state[i] = kSbox[state[i]];
    }
}

void shift_rows(std::uint8_t state[16]) {
    const std::uint8_t tmp[16] = {
        state[0], state[5], state[10], state[15], state[4], state[9],
        state[14], state[3], state[8], state[13], state[2], state[7],
        state[12], state[1], state[6], state[11],
    };
    std::memcpy(state, tmp, sizeof(tmp));
}

void mix_columns(std::uint8_t state[16]) {
    for (std::size_t column = 0; column < 4; ++column) {
        std::uint8_t* c = state + column * 4;
        const std::uint8_t a0 = c[0];
        const std::uint8_t a1 = c[1];
        const std::uint8_t a2 = c[2];
        const std::uint8_t a3 = c[3];
        const std::uint8_t t = static_cast<std::uint8_t>(a0 ^ a1 ^ a2 ^ a3);
        c[0] = static_cast<std::uint8_t>(
            a0 ^ t ^ xtime(static_cast<std::uint8_t>(a0 ^ a1)));
        c[1] = static_cast<std::uint8_t>(
            a1 ^ t ^ xtime(static_cast<std::uint8_t>(a1 ^ a2)));
        c[2] = static_cast<std::uint8_t>(
            a2 ^ t ^ xtime(static_cast<std::uint8_t>(a2 ^ a3)));
        c[3] = static_cast<std::uint8_t>(
            a3 ^ t ^ xtime(static_cast<std::uint8_t>(a3 ^ a0)));
    }
}

void add_round_key(std::uint8_t state[16], const std::uint8_t* round_key) {
    for (std::size_t i = 0; i < 16; ++i) {
        state[i] ^= round_key[i];
    }
}

Block double_block(const Block& input) {
    Block output{};
    const bool msb = (input[0] & 0x80U) != 0;
    for (std::size_t i = 0; i < 15; ++i) {
        output[i] = static_cast<std::uint8_t>((input[i] << 1U) |
                                               (input[i + 1] >> 7U));
    }
    output[15] = static_cast<std::uint8_t>(input[15] << 1U);
    if (msb) {
        output[15] ^= 0x87U;
    }
    return output;
}

void xor_block(Block& dst, const Block& src) {
    for (std::size_t i = 0; i < 16; ++i) {
        dst[i] ^= src[i];
    }
}

}  // namespace

Aes128::Aes128(const Key& key) {
    std::memcpy(round_keys_.data(), key.data(), 16);
    std::size_t bytes_generated = 16;
    std::size_t rcon_index = 0;

    while (bytes_generated < round_keys_.size()) {
        std::uint8_t temp[4];
        std::memcpy(temp, round_keys_.data() + bytes_generated - 4, 4);

        if (bytes_generated % 16 == 0) {
            const std::uint8_t first = temp[0];
            temp[0] = static_cast<std::uint8_t>(kSbox[temp[1]] ^ kRcon[rcon_index++]);
            temp[1] = kSbox[temp[2]];
            temp[2] = kSbox[temp[3]];
            temp[3] = kSbox[first];
        }

        for (std::size_t i = 0; i < 4; ++i) {
            round_keys_[bytes_generated] =
                static_cast<std::uint8_t>(round_keys_[bytes_generated - 16] ^ temp[i]);
            ++bytes_generated;
        }
    }
}

void Aes128::encrypt_block(const Block& in, Block& out) const {
    std::uint8_t state[16];
    std::memcpy(state, in.data(), 16);
    add_round_key(state, round_keys_.data());

    for (std::size_t round = 1; round <= 9; ++round) {
        sub_bytes(state);
        shift_rows(state);
        mix_columns(state);
        add_round_key(state, round_keys_.data() + round * 16);
    }

    sub_bytes(state);
    shift_rows(state);
    add_round_key(state, round_keys_.data() + 160);
    std::memcpy(out.data(), state, 16);
}

Block Aes128::encrypt_block(const Block& in) const {
    Block out{};
    encrypt_block(in, out);
    return out;
}

Block aes128_cmac(const Key& key, const std::uint8_t* data, std::size_t size) {
    Aes128 aes(key);

    Block zero{};
    const Block l = aes.encrypt_block(zero);
    const Block k1 = double_block(l);
    const Block k2 = double_block(k1);

    const std::size_t block_count = (size + 15U) / 16U;
    const bool complete = size != 0 && size % 16U == 0;

    if (size == 0) {
        Block padded{};
        padded[0] = 0x80U;
        xor_block(padded, k2);
        return aes.encrypt_block(padded);
    }

    Block last{};
    if (complete) {
        std::memcpy(last.data(), data + (block_count - 1U) * 16U, 16);
        xor_block(last, k1);
    } else {
        const std::size_t remainder = size % 16U;
        const std::size_t offset = (block_count - 1U) * 16U;
        std::memcpy(last.data(), data + offset, remainder);
        last[remainder] = 0x80U;
        xor_block(last, k2);
    }

    Block chain{};
    for (std::size_t i = 0; i + 1U < block_count; ++i) {
        Block block{};
        std::memcpy(block.data(), data + i * 16U, 16);
        xor_block(chain, block);
        chain = aes.encrypt_block(chain);
    }
    xor_block(chain, last);
    return aes.encrypt_block(chain);
}

Block aes128_cbc_mac(const Key& key, const std::uint8_t* data, std::size_t size) {
    if (size % 16U != 0) {
        throw std::invalid_argument("CBC-MAC input must be block aligned");
    }
    Aes128 aes(key);
    Block chain{};
    for (std::size_t offset = 0; offset < size; offset += 16U) {
        Block block{};
        std::memcpy(block.data(), data + offset, 16);
        xor_block(chain, block);
        chain = aes.encrypt_block(chain);
    }
    return chain;
}

bool constant_time_equal(const std::uint8_t* lhs, const std::uint8_t* rhs,
                         std::size_t size) {
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < size; ++i) {
        diff = static_cast<std::uint8_t>(diff | (lhs[i] ^ rhs[i]));
    }
    return diff == 0;
}

}  // namespace scion_epic
