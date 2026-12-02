#include "reference_crypto.hpp"

#include <cstring>

namespace nrpc_test {

namespace {

std::uint32_t rotate_right(std::uint32_t value, std::uint32_t count) {
    return (value >> count) | (value << (32 - count));
}

constexpr std::uint32_t kSha256Constants[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

void sha256_compress(std::uint32_t state[8], const std::uint8_t block[64]) {
    std::uint32_t words[64];
    for (std::size_t index = 0; index < 16; ++index) {
        words[index] = (static_cast<std::uint32_t>(block[index * 4]) << 24) |
                       (static_cast<std::uint32_t>(block[index * 4 + 1]) << 16) |
                       (static_cast<std::uint32_t>(block[index * 4 + 2]) << 8) |
                       static_cast<std::uint32_t>(block[index * 4 + 3]);
    }
    for (std::size_t index = 16; index < 64; ++index) {
        const std::uint32_t x15 = words[index - 15];
        const std::uint32_t x2 = words[index - 2];
        const std::uint32_t s0 = rotate_right(x15, 7) ^ rotate_right(x15, 18) ^ (x15 >> 3);
        const std::uint32_t s1 = rotate_right(x2, 17) ^ rotate_right(x2, 19) ^ (x2 >> 10);
        words[index] = words[index - 16] + s0 + words[index - 7] + s1;
    }

    std::uint32_t a = state[0];
    std::uint32_t b = state[1];
    std::uint32_t c = state[2];
    std::uint32_t d = state[3];
    std::uint32_t e = state[4];
    std::uint32_t f = state[5];
    std::uint32_t g = state[6];
    std::uint32_t h = state[7];

    for (std::size_t index = 0; index < 64; ++index) {
        const std::uint32_t s1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
        const std::uint32_t chosen = (e & f) ^ (~e & g);
        const std::uint32_t temp1 = h + s1 + chosen + kSha256Constants[index] + words[index];
        const std::uint32_t s0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = s0 + majority;

        h = g;
        g = f;
        f = e;
        e = d + temp1;
        d = c;
        c = b;
        b = a;
        a = temp1 + temp2;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

constexpr std::uint8_t kAesSbox[256] = {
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
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16
};

std::uint8_t aes_xtime(std::uint8_t value) {
    return static_cast<std::uint8_t>((value << 1) ^ ((value & 0x80u) ? 0x1bu : 0x00u));
}

void aes_key_expansion(const std::uint8_t key[16], std::uint8_t round_keys[176]) {
    std::memcpy(round_keys, key, 16);
    std::uint8_t rcon = 1;
    for (std::size_t offset = 16; offset < 176; offset += 4) {
        std::uint8_t temp[4] = {
            round_keys[offset - 4], round_keys[offset - 3],
            round_keys[offset - 2], round_keys[offset - 1]
        };
        if (offset % 16 == 0) {
            const std::uint8_t rotated[4] = {temp[1], temp[2], temp[3], temp[0]};
            for (std::size_t index = 0; index < 4; ++index) {
                temp[index] = kAesSbox[rotated[index]];
            }
            temp[0] ^= rcon;
            rcon = static_cast<std::uint8_t>(aes_xtime(rcon));
        }
        for (std::size_t index = 0; index < 4; ++index) {
            round_keys[offset + index] =
                static_cast<std::uint8_t>(round_keys[offset - 16 + index] ^ temp[index]);
        }
    }
}

void aes_add_round_key(std::uint8_t state[16], const std::uint8_t round_key[16]) {
    for (std::size_t index = 0; index < 16; ++index) {
        state[index] ^= round_key[index];
    }
}

void aes_sub_bytes(std::uint8_t state[16]) {
    for (std::size_t index = 0; index < 16; ++index) {
        state[index] = kAesSbox[state[index]];
    }
}

void aes_shift_rows(std::uint8_t state[16]) {
    std::uint8_t previous[16];
    std::memcpy(previous, state, sizeof(previous));
    for (std::size_t row = 0; row < 4; ++row) {
        for (std::size_t column = 0; column < 4; ++column) {
            state[row + 4 * column] =
                previous[row + 4 * ((column + row) % 4)];
        }
    }
}

void aes_mix_columns(std::uint8_t state[16]) {
    for (std::size_t column = 0; column < 4; ++column) {
        std::uint8_t* bytes = state + 4 * column;
        const std::uint8_t a0 = bytes[0];
        const std::uint8_t a1 = bytes[1];
        const std::uint8_t a2 = bytes[2];
        const std::uint8_t a3 = bytes[3];
        bytes[0] = static_cast<std::uint8_t>(aes_xtime(a0) ^ (aes_xtime(a1) ^ a1) ^ a2 ^ a3);
        bytes[1] = static_cast<std::uint8_t>(a0 ^ aes_xtime(a1) ^ (aes_xtime(a2) ^ a2) ^ a3);
        bytes[2] = static_cast<std::uint8_t>(a0 ^ a1 ^ aes_xtime(a2) ^ (aes_xtime(a3) ^ a3));
        bytes[3] = static_cast<std::uint8_t>((aes_xtime(a0) ^ a0) ^ a1 ^ a2 ^ aes_xtime(a3));
    }
}

void aes128_encrypt_block(const std::uint8_t key[16],
                          const std::uint8_t input[16],
                          std::uint8_t output[16]) {
    std::uint8_t round_keys[176];
    aes_key_expansion(key, round_keys);
    std::uint8_t state[16];
    std::memcpy(state, input, 16);

    aes_add_round_key(state, round_keys);
    for (std::size_t round = 1; round < 10; ++round) {
        aes_sub_bytes(state);
        aes_shift_rows(state);
        aes_mix_columns(state);
        aes_add_round_key(state, round_keys + round * 16);
    }
    aes_sub_bytes(state);
    aes_shift_rows(state);
    aes_add_round_key(state, round_keys + 160);
    std::memcpy(output, state, 16);
}

}  // namespace

void sha256(const std::uint8_t* data, std::size_t length, std::uint8_t digest[32]) {
    std::uint32_t state[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    std::uint8_t buffer[64]{};
    std::size_t buffer_length = 0;
    std::uint64_t total_bits = 0;

    for (std::size_t index = 0; index < length; ++index) {
        buffer[buffer_length++] = data[index];
        if (buffer_length == 64) {
            sha256_compress(state, buffer);
            buffer_length = 0;
        }
    }
    total_bits = static_cast<std::uint64_t>(length) * 8;

    buffer[buffer_length++] = 0x80;
    if (buffer_length > 56) {
        while (buffer_length < 64) {
            buffer[buffer_length++] = 0;
        }
        sha256_compress(state, buffer);
        buffer_length = 0;
    }
    while (buffer_length < 56) {
        buffer[buffer_length++] = 0;
    }
    for (std::size_t index = 0; index < 8; ++index) {
        buffer[56 + index] = static_cast<std::uint8_t>(total_bits >> (56 - 8 * index));
    }
    sha256_compress(state, buffer);

    for (std::size_t index = 0; index < 8; ++index) {
        digest[index * 4] = static_cast<std::uint8_t>(state[index] >> 24);
        digest[index * 4 + 1] = static_cast<std::uint8_t>(state[index] >> 16);
        digest[index * 4 + 2] = static_cast<std::uint8_t>(state[index] >> 8);
        digest[index * 4 + 3] = static_cast<std::uint8_t>(state[index]);
    }
}

void hmac_sha256(const std::uint8_t* key,
                 std::size_t key_length,
                 const std::uint8_t* message,
                 std::size_t message_length,
                 std::uint8_t digest[32]) {
    std::uint8_t normalized_key[64]{};
    if (key_length > 64) {
        sha256(key, key_length, normalized_key);
    } else if (key_length > 0) {
        std::memcpy(normalized_key, key, key_length);
    }

    std::uint8_t ipad[64]{};
    std::uint8_t opad[64]{};
    for (std::size_t index = 0; index < 64; ++index) {
        ipad[index] = static_cast<std::uint8_t>(normalized_key[index] ^ 0x36);
        opad[index] = static_cast<std::uint8_t>(normalized_key[index] ^ 0x5c);
    }

    std::uint8_t inner_input[64 + 1024];
    std::memcpy(inner_input, ipad, 64);
    std::memcpy(inner_input + 64, message, message_length);
    std::uint8_t inner_digest[32];
    sha256(inner_input, 64 + message_length, inner_digest);

    std::uint8_t outer_input[64 + 32];
    std::memcpy(outer_input, opad, 64);
    std::memcpy(outer_input + 64, inner_digest, 32);
    sha256(outer_input, sizeof(outer_input), digest);
}

bool aes128_cfb8_encrypt(const nrpc::SessionKey& key,
                         const std::array<std::uint8_t, 16>& iv,
                         const std::uint8_t* input,
                         std::size_t input_length,
                         std::uint8_t* output) {
    if (input == nullptr || output == nullptr) {
        return false;
    }

    std::array<std::uint8_t, 16> feedback = iv;
    for (std::size_t index = 0; index < input_length; ++index) {
        std::array<std::uint8_t, 16> keystream{};
        aes128_encrypt_block(key.data(), feedback.data(), keystream.data());
        output[index] = static_cast<std::uint8_t>(input[index] ^ keystream[0]);
        std::memmove(feedback.data(), feedback.data() + 1, 15);
        feedback[15] = output[index];
    }
    return true;
}

nrpc::CryptoCallbacks make_callbacks() {
    nrpc::CryptoCallbacks callbacks;
    callbacks.hmac_sha256 = [](const std::uint8_t* key,
                                std::size_t key_length,
                                const std::uint8_t* message,
                                std::size_t message_length,
                                std::uint8_t* digest) -> bool {
        hmac_sha256(key, key_length, message, message_length, digest);
        return true;
    };
    callbacks.aes128_cfb8_encrypt = [](const nrpc::SessionKey& key,
                                       const std::array<std::uint8_t, 16>& iv,
                                       const std::uint8_t* input,
                                       std::size_t input_length,
                                       std::uint8_t* output) -> bool {
        return aes128_cfb8_encrypt(key, iv, input, input_length, output);
    };
    return callbacks;
}

}  // namespace nrpc_test
