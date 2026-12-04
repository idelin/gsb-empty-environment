#include "tcp_ao/crypto.hpp"

#include <algorithm>
#include <cstring>

namespace tcp_ao {

namespace {

uint32_t rotl32(uint32_t value, unsigned count) {
    return (value << count) | (value >> (32 - count));
}

class Sha1 {
public:
    void update(ByteView bytes) {
        total_length_ += bytes.size();
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            buffer_[buffer_length_++] = bytes[i];
            if (buffer_length_ == 64) {
                transform(buffer_.data());
                buffer_length_ = 0;
            }
        }
    }

    std::array<uint8_t, 20> final_digest() {
        const uint64_t bit_length = total_length_ * 8ULL;
        buffer_[buffer_length_++] = 0x80;

        if (buffer_length_ > 56) {
            while (buffer_length_ < 64) {
                buffer_[buffer_length_++] = 0;
            }
            transform(buffer_.data());
            buffer_length_ = 0;
        }
        while (buffer_length_ < 56) {
            buffer_[buffer_length_++] = 0;
        }
        write_be64(buffer_.data() + 56, bit_length);
        transform(buffer_.data());

        std::array<uint8_t, 20> digest{};
        for (int i = 0; i < 5; ++i) {
            write_be32(digest.data() + i * 4, state_[i]);
        }
        return digest;
    }

private:
    static void write_be64(uint8_t* out, uint64_t value) {
        for (int i = 7; i >= 0; --i) {
            out[i] = static_cast<uint8_t>(value & 0xFF);
            value >>= 8;
        }
    }

    void transform(const uint8_t* block) {
        uint32_t words[80];
        for (int i = 0; i < 16; ++i) {
            words[i] = read_be32(block + i * 4);
        }
        for (int i = 16; i < 80; ++i) {
            words[i] = rotl32(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16], 1);
        }

        uint32_t a = state_[0];
        uint32_t b = state_[1];
        uint32_t c = state_[2];
        uint32_t d = state_[3];
        uint32_t e = state_[4];

        for (int i = 0; i < 80; ++i) {
            uint32_t function;
            uint32_t constant;
            if (i < 20) {
                function = (b & c) | ((~b) & d);
                constant = 0x5A827999U;
            } else if (i < 40) {
                function = b ^ c ^ d;
                constant = 0x6ED9EBA1U;
            } else if (i < 60) {
                function = (b & c) | (b & d) | (c & d);
                constant = 0x8F1BBCDCU;
            } else {
                function = b ^ c ^ d;
                constant = 0xCA62C1D6U;
            }

            const uint32_t temp = rotl32(a, 5) + function + e + constant + words[i];
            e = d;
            d = c;
            c = rotl32(b, 30);
            b = a;
            a = temp;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
    }

    uint32_t state_[5] = {0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U, 0xC3D2E1F0U};
    std::array<uint8_t, 64> buffer_{};
    std::size_t buffer_length_ = 0;
    uint64_t total_length_ = 0;
};

constexpr uint8_t kAesSbox[256] = {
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

uint8_t xtime(uint8_t value) {
    return static_cast<uint8_t>((value << 1) ^ ((value & 0x80) ? 0x1B : 0x00));
}

std::array<uint8_t, 176> aes128_key_expansion(ByteView key) {
    std::array<uint8_t, 176> round_keys{};
    std::copy(key.begin(), key.end(), round_keys.begin());
    static const uint8_t rcon[10] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36};

    for (int word = 4; word < 44; ++word) {
        uint8_t temp[4] = {
            round_keys[(word - 1) * 4 + 0],
            round_keys[(word - 1) * 4 + 1],
            round_keys[(word - 1) * 4 + 2],
            round_keys[(word - 1) * 4 + 3],
        };
        if (word % 4 == 0) {
            const uint8_t rotated[4] = {temp[1], temp[2], temp[3], temp[0]};
            for (int j = 0; j < 4; ++j) {
                temp[j] = kAesSbox[rotated[j]];
            }
            temp[0] ^= rcon[(word / 4) - 1];
        }
        for (int j = 0; j < 4; ++j) {
            round_keys[word * 4 + j] = round_keys[(word - 4) * 4 + j] ^ temp[j];
        }
    }
    return round_keys;
}

void aes_add_round_key(std::array<uint8_t, 16>& state, const uint8_t* round_key) {
    for (int i = 0; i < 16; ++i) {
        state[i] ^= round_key[i];
    }
}

void aes_sub_bytes(std::array<uint8_t, 16>& state) {
    for (uint8_t& byte : state) {
        byte = kAesSbox[byte];
    }
}

void aes_shift_rows(std::array<uint8_t, 16>& state) {
    std::array<uint8_t, 16> original = state;
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) {
            state[row + column * 4] = original[row + ((column + row) % 4) * 4];
        }
    }
}

void aes_mix_columns(std::array<uint8_t, 16>& state) {
    for (int column = 0; column < 4; ++column) {
        uint8_t* a = state.data() + column * 4;
        const uint8_t all_xor = static_cast<uint8_t>(a[0] ^ a[1] ^ a[2] ^ a[3]);
        const uint8_t first = a[0];
        a[0] ^= all_xor ^ xtime(static_cast<uint8_t>(a[0] ^ a[1]));
        a[1] ^= all_xor ^ xtime(static_cast<uint8_t>(a[1] ^ a[2]));
        a[2] ^= all_xor ^ xtime(static_cast<uint8_t>(a[2] ^ a[3]));
        a[3] ^= all_xor ^ xtime(static_cast<uint8_t>(a[3] ^ first));
    }
}

std::array<uint8_t, 16> aes128_encrypt_block(ByteView key, const std::array<uint8_t, 16>& block) {
    if (key.size() != 16) {
        return {};
    }
    const auto round_keys = aes128_key_expansion(key);
    std::array<uint8_t, 16> state = block;

    aes_add_round_key(state, round_keys.data());
    for (int round = 1; round < 10; ++round) {
        aes_sub_bytes(state);
        aes_shift_rows(state);
        aes_mix_columns(state);
        aes_add_round_key(state, round_keys.data() + round * 16);
    }
    aes_sub_bytes(state);
    aes_shift_rows(state);
    aes_add_round_key(state, round_keys.data() + 160);
    return state;
}

std::array<uint8_t, 16> cmac_left_shift(const std::array<uint8_t, 16>& input) {
    std::array<uint8_t, 16> output{};
    uint8_t carry = 0;
    for (int i = 15; i >= 0; --i) {
        const uint8_t next_carry = static_cast<uint8_t>(input[i] >> 7);
        output[i] = static_cast<uint8_t>((input[i] << 1) | carry);
        carry = next_carry;
    }
    return output;
}

} // namespace

const char* mac_algorithm_name(MacAlgorithm algorithm) {
    switch (algorithm) {
    case MacAlgorithm::HmacSha1_96:
        return "HMAC-SHA-1-96";
    case MacAlgorithm::Aes128Cmac_96:
        return "AES-128-CMAC-96";
    }
    return "unknown";
}

std::size_t traffic_key_length(MacAlgorithm algorithm) {
    return algorithm == MacAlgorithm::HmacSha1_96 ? 20 : 16;
}

std::size_t mac_length(MacAlgorithm algorithm) {
    (void)algorithm;
    return 12;
}

std::array<uint8_t, 20> hmac_sha1(ByteView key, ByteView message) {
    std::array<uint8_t, 64> key_block{};
    if (key.size() > 64) {
        Sha1 key_hash;
        key_hash.update(key);
        const auto digest = key_hash.final_digest();
        std::copy(digest.begin(), digest.end(), key_block.begin());
    } else if (!key.empty()) {
        std::copy(key.begin(), key.end(), key_block.begin());
    }

    std::array<uint8_t, 64> inner_pad{};
    std::array<uint8_t, 64> outer_pad{};
    for (std::size_t i = 0; i < 64; ++i) {
        inner_pad[i] = static_cast<uint8_t>(key_block[i] ^ 0x36);
        outer_pad[i] = static_cast<uint8_t>(key_block[i] ^ 0x5C);
    }

    Sha1 inner;
    inner.update(ByteView(inner_pad.data(), inner_pad.size()));
    inner.update(message);
    const auto inner_digest = inner.final_digest();

    Sha1 outer;
    outer.update(ByteView(outer_pad.data(), outer_pad.size()));
    outer.update(ByteView(inner_digest.data(), inner_digest.size()));
    return outer.final_digest();
}

std::array<uint8_t, 16> aes128_cmac(ByteView key, ByteView message) {
    const std::array<uint8_t, 16> zero_block{};
    const auto subkey_base = aes128_encrypt_block(key, zero_block);
    const bool base_overflow = (subkey_base[0] & 0x80) != 0;
    auto k1 = cmac_left_shift(subkey_base);
    if (base_overflow) {
        k1[15] ^= 0x87;
    }
    const bool k1_overflow = (k1[0] & 0x80) != 0;
    auto k2 = cmac_left_shift(k1);
    if (k1_overflow) {
        k2[15] ^= 0x87;
    }

    const std::size_t full_blocks = message.size() / 16;
    const std::size_t remainder = message.size() % 16;
    const bool complete_final = message.size() != 0 && remainder == 0;
    const std::size_t ordinary_blocks = complete_final ? full_blocks - 1 : full_blocks;

    std::array<uint8_t, 16> mac{};
    for (std::size_t block = 0; block < ordinary_blocks; ++block) {
        std::array<uint8_t, 16> input_block{};
        std::copy(message.data() + block * 16, message.data() + (block + 1) * 16, input_block.begin());
        for (int i = 0; i < 16; ++i) {
            input_block[i] ^= mac[i];
        }
        mac = aes128_encrypt_block(key, input_block);
    }

    std::array<uint8_t, 16> final_block{};
    if (message.empty()) {
        final_block[0] = 0x80;
        for (int i = 0; i < 16; ++i) {
            final_block[i] ^= k2[i];
        }
    } else if (complete_final) {
        std::copy(message.data() + (full_blocks - 1) * 16, message.data() + full_blocks * 16,
                  final_block.begin());
        for (int i = 0; i < 16; ++i) {
            final_block[i] ^= k1[i];
        }
    } else {
        std::copy(message.data() + full_blocks * 16, message.data() + message.size(), final_block.begin());
        final_block[remainder] = 0x80;
        for (int i = 0; i < 16; ++i) {
            final_block[i] ^= k2[i];
        }
    }

    for (int i = 0; i < 16; ++i) {
        final_block[i] ^= mac[i];
    }
    return aes128_encrypt_block(key, final_block);
}

std::array<uint8_t, 16> aes_cmac_prf_128(ByteView master_key, ByteView input) {
    if (master_key.size() == 16) {
        return aes128_cmac(master_key, input);
    }
    const std::array<uint8_t, 16> zero_key{};
    const auto derived_key = aes128_cmac(ByteView(zero_key.data(), zero_key.size()), master_key);
    return aes128_cmac(ByteView(derived_key.data(), derived_key.size()), input);
}

std::array<uint8_t, 12> compute_mac_96(MacAlgorithm algorithm, ByteView traffic_key, ByteView message) {
    if (algorithm == MacAlgorithm::HmacSha1_96) {
        const auto full = hmac_sha1(traffic_key, message);
        std::array<uint8_t, 12> truncated{};
        std::copy(full.begin(), full.begin() + 12, truncated.begin());
        return truncated;
    }
    const auto full = aes128_cmac(traffic_key, message);
    std::array<uint8_t, 12> truncated{};
    std::copy(full.begin(), full.begin() + 12, truncated.begin());
    return truncated;
}

std::vector<uint8_t> derive_rfc5926_traffic_key(MacAlgorithm algorithm, ByteView master_key,
                                                ByteView connection_context) {
    constexpr uint8_t kLabel[] = {'T', 'C', 'P', '-', 'A', 'O'};
    const uint16_t output_bits = static_cast<uint16_t>(traffic_key_length(algorithm) * 8);

    std::vector<uint8_t> input;
    input.reserve(1 + sizeof(kLabel) + connection_context.size() + 2);
    input.push_back(1);
    input.insert(input.end(), kLabel, kLabel + sizeof(kLabel));
    input.insert(input.end(), connection_context.begin(), connection_context.end());
    const std::size_t length_offset = input.size();
    input.push_back(0);
    input.push_back(0);
    write_be16(input.data() + length_offset, output_bits);

    if (algorithm == MacAlgorithm::HmacSha1_96) {
        const auto key = hmac_sha1(master_key, ByteView(input.data(), input.size()));
        return std::vector<uint8_t>(key.begin(), key.end());
    }
    const auto key = aes_cmac_prf_128(master_key, ByteView(input.data(), input.size()));
    return std::vector<uint8_t>(key.begin(), key.end());
}

} // namespace tcp_ao
