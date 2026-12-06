#include "p25_security/aes.hpp"

#include <algorithm>
#include <cstring>

namespace p25sec {
namespace {

constexpr Byte kSbox[256] = {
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

constexpr Byte kRcon[14] = {
    0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36, 0x6c, 0xd8, 0xab, 0x7d,
};

std::uint32_t rotate_word_left(std::uint32_t word, unsigned shift) noexcept {
    return (word << shift) | (word >> (32U - shift));
}

std::uint32_t substitute_word(std::uint32_t word) noexcept {
    return (static_cast<std::uint32_t>(kSbox[(word >> 24) & 0xFFU]) << 24) |
           (static_cast<std::uint32_t>(kSbox[(word >> 16) & 0xFFU]) << 16) |
           (static_cast<std::uint32_t>(kSbox[(word >> 8) & 0xFFU]) << 8) |
           static_cast<std::uint32_t>(kSbox[word & 0xFFU]);
}

Byte gmul2(Byte value) noexcept {
    return static_cast<Byte>((value << 1) ^ ((value & 0x80U) != 0 ? 0x1BU : 0x00U));
}

Byte gmul3(Byte value) noexcept {
    return static_cast<Byte>(gmul2(value) ^ value);
}

} // namespace

AesCore::AesCore(const Byte* key, std::size_t key_size) {
    if (key_size != 16 && key_size != 32) {
        return;
    }
    const int words_per_key = static_cast<int>(key_size / 4U);
    rounds_ = words_per_key + 6;
    const int total_words = 4 * (rounds_ + 1);

    for (int word = 0; word < words_per_key; ++word) {
        const std::size_t offset = static_cast<std::size_t>(word) * 4U;
        round_keys_[word] = (static_cast<std::uint32_t>(key[offset]) << 24) |
                            (static_cast<std::uint32_t>(key[offset + 1]) << 16) |
                            (static_cast<std::uint32_t>(key[offset + 2]) << 8) |
                            static_cast<std::uint32_t>(key[offset + 3]);
    }

    for (int word = words_per_key; word < total_words; ++word) {
        std::uint32_t temp = round_keys_[word - 1];
        if (word % words_per_key == 0) {
            temp = rotate_word_left(temp, 8);
            temp = substitute_word(temp);
            temp ^= static_cast<std::uint32_t>(kRcon[word / words_per_key - 1]) << 24;
        } else if (words_per_key > 6 && word % words_per_key == 4) {
            temp = substitute_word(temp);
        }
        round_keys_[word] = round_keys_[word - words_per_key] ^ temp;
    }
}

void AesCore::encrypt_block(const Byte input[16], Byte output[16]) const {
    if (rounds_ == 0) {
        return;
    }

    Byte state[4][4];
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            state[row][column] = input[row + 4 * column];
        }
    }

    auto add_round_key = [&](int round) {
        for (int column = 0; column < 4; ++column) {
            const std::uint32_t word = round_keys_[4 * round + column];
            for (int row = 0; row < 4; ++row) {
                const Byte key_byte = static_cast<Byte>((word >> (24 - 8 * row)) & 0xFFU);
                state[row][column] = static_cast<Byte>(state[row][column] ^ key_byte);
            }
        }
    };

    auto substitute_bytes = [&]() {
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                state[row][column] = kSbox[state[row][column]];
            }
        }
    };

    auto shift_rows = [&]() {
        Byte shifted[4][4];
        for (int row = 0; row < 4; ++row) {
            for (int column = 0; column < 4; ++column) {
                shifted[row][column] = state[row][(column + row) % 4];
            }
        }
        std::memcpy(state, shifted, sizeof(state));
    };

    auto mix_columns = [&]() {
        for (int column = 0; column < 4; ++column) {
            const Byte a0 = state[0][column];
            const Byte a1 = state[1][column];
            const Byte a2 = state[2][column];
            const Byte a3 = state[3][column];
            state[0][column] = static_cast<Byte>(gmul2(a0) ^ gmul3(a1) ^ a2 ^ a3);
            state[1][column] = static_cast<Byte>(a0 ^ gmul2(a1) ^ gmul3(a2) ^ a3);
            state[2][column] = static_cast<Byte>(a0 ^ a1 ^ gmul2(a2) ^ gmul3(a3));
            state[3][column] = static_cast<Byte>(gmul3(a0) ^ a1 ^ a2 ^ gmul2(a3));
        }
    };

    add_round_key(0);
    for (int round = 1; round < rounds_; ++round) {
        substitute_bytes();
        shift_rows();
        mix_columns();
        add_round_key(round);
    }
    substitute_bytes();
    shift_rows();
    add_round_key(rounds_);

    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            output[row + 4 * column] = state[row][column];
        }
    }
}

AesBlock AesCore::encrypt_block(const AesBlock& input) const {
    AesBlock output{};
    encrypt_block(input.data(), output.data());
    return output;
}

Bytes aes128_cbc_mac(const Aes128Key& key, const Byte* message, std::size_t length) {
    AesCore cipher(key.data(), key.size());
    Bytes padded;
    padded.reserve(((length / 16U) + 1U) * 16U);
    padded.insert(padded.end(), message, message + length);
    while (padded.size() % 16U != 0U) {
        padded.push_back(0);
    }

    AesBlock mac{};
    for (std::size_t offset = 0; offset < padded.size(); offset += 16U) {
        AesBlock chained{};
        for (std::size_t index = 0; index < 16U; ++index) {
            chained[index] = static_cast<Byte>(mac[index] ^ padded[offset + index]);
        }
        mac = cipher.encrypt_block(chained);
    }
    return Bytes(mac.begin(), mac.end());
}

Bytes aes128_cbc_mac(const Aes128Key& key, const Bytes& message) {
    return aes128_cbc_mac(key, message.data(), message.size());
}

std::uint32_t mac_to_res1(const Bytes& mac) noexcept {
    if (mac.size() < 4) {
        return 0;
    }
    return load_be32(mac.data());
}

std::uint32_t mac_to_res1(const AesBlock& mac) noexcept {
    return load_be32(mac.data());
}

AesBlock mi_to_iv(const Mi& mi) noexcept {
    AesBlock iv{};
    for (std::size_t index = 0; index < mi.size(); ++index) {
        iv[index] = mi[index];
    }
    return iv;
}

Aes256OfbStream::Aes256OfbStream(const Aes256Key& key, const Mi& mi,
                                 std::size_t discarded_leading_blocks)
    : cipher_(key.data(), key.size()), feedback_(mi_to_iv(mi)) {
    for (std::size_t block = 0; block < discarded_leading_blocks; ++block) {
        feedback_ = cipher_.encrypt_block(feedback_);
    }
}

Bytes Aes256OfbStream::generate_keystream(std::size_t length) {
    Bytes keystream;
    keystream.reserve(length);
    while (keystream.size() < length) {
        if (keystream_position_ == 16U) {
            feedback_ = cipher_.encrypt_block(feedback_);
            keystream_block_ = feedback_;
            keystream_position_ = 0;
        }
        const std::size_t available = std::min<std::size_t>(
            16U - keystream_position_, length - keystream.size());
        keystream.insert(keystream.end(),
                         keystream_block_.begin() + static_cast<std::ptrdiff_t>(keystream_position_),
                         keystream_block_.begin() +
                             static_cast<std::ptrdiff_t>(keystream_position_ + available));
        keystream_position_ += available;
    }
    return keystream;
}

void Aes256OfbStream::apply(const Byte* input, Byte* output, std::size_t length) {
    Bytes keystream = generate_keystream(length);
    for (std::size_t index = 0; index < length; ++index) {
        output[index] = static_cast<Byte>(input[index] ^ keystream[index]);
    }
}

Bytes Aes256OfbStream::apply(const Bytes& input) {
    Bytes output(input.size());
    apply(input.data(), output.data(), input.size());
    return output;
}

Bytes aes256_ofb_crypt(const Aes256Key& key, const Mi& mi, const Byte* input,
                      std::size_t length, std::size_t discarded_leading_blocks) {
    Aes256OfbStream stream(key, mi, discarded_leading_blocks);
    Bytes output(length);
    stream.apply(input, output.data(), length);
    return output;
}

Bytes aes256_ofb_crypt(const Aes256Key& key, const Mi& mi, const Bytes& input,
                       std::size_t discarded_leading_blocks) {
    return aes256_ofb_crypt(key, mi, input.data(), input.size(), discarded_leading_blocks);
}

} // namespace p25sec
