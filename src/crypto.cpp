#include "mikey/crypto.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace mikey::crypto {
namespace {

constexpr std::array<std::uint32_t, 64> kSha256K = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU,
    0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U,
    0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U,
    0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U,
    0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
    0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
    0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U,
    0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U, 0x1e376c08U,
    0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU,
    0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

std::uint32_t rotr(std::uint32_t value, unsigned shift) {
    return (value >> shift) | (value << (32U - shift));
}

std::uint32_t load_be32(const std::uint8_t* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

void store_be32(std::uint8_t* out, std::uint32_t value) {
    out[0] = static_cast<std::uint8_t>(value >> 24U);
    out[1] = static_cast<std::uint8_t>(value >> 16U);
    out[2] = static_cast<std::uint8_t>(value >> 8U);
    out[3] = static_cast<std::uint8_t>(value);
}

void sha256_transform(std::array<std::uint32_t, 8>& state,
                      const std::uint8_t block[64]) {
    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i) {
        w[i] = load_be32(block + i * 4);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 =
            rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3U);
        const std::uint32_t s1 =
            rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10U);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    std::uint32_t a = state[0];
    std::uint32_t b = state[1];
    std::uint32_t c = state[2];
    std::uint32_t d = state[3];
    std::uint32_t e = state[4];
    std::uint32_t f = state[5];
    std::uint32_t g = state[6];
    std::uint32_t h = state[7];

    for (std::size_t i = 0; i < 64; ++i) {
        const std::uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const std::uint32_t ch = (e & f) ^ (~e & g);
        const std::uint32_t temp1 = h + s1 + ch + kSha256K[i] + w[i];
        const std::uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = s0 + maj;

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

constexpr std::array<std::uint8_t, 256> kAesSbox = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67,
    0x2b, 0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59,
    0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7,
    0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1,
    0x71, 0xd8, 0x31, 0x15, 0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05,
    0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83,
    0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29,
    0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b,
    0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf, 0xd0, 0xef, 0xaa,
    0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c,
    0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc,
    0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec,
    0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19,
    0x73, 0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee,
    0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49,
    0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4,
    0xea, 0x65, 0x7a, 0xae, 0x08, 0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6,
    0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a, 0x70,
    0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9,
    0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e,
    0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf, 0x8c, 0xa1,
    0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0,
    0x54, 0xbb, 0x16};

constexpr std::array<std::uint8_t, 10> kAesRcon = {
    0x01, 0x02, 0x04, 0x08, 0x10,
    0x20, 0x40, 0x80, 0x1b, 0x36};

std::uint8_t xtime(std::uint8_t value) {
    const unsigned int widened = value;
    return static_cast<std::uint8_t>(
        (widened << 1U) ^ ((value & 0x80U) ? 0x1bU : 0x00U));
}

class Aes128 {
public:
    explicit Aes128(ByteView key) {
        static constexpr std::uint8_t zero[16] = {};
        const std::uint8_t* key_data = key.data();
        std::array<std::uint8_t, 16> temp{};
        if (key.size() != 16) {
            key_data = zero;
        } else {
            std::memcpy(temp.data(), key.data(), 16);
            key_data = temp.data();
        }
        expand_key(key_data);
    }

    void encrypt(const std::uint8_t in[16], std::uint8_t out[16]) const {
        std::array<std::uint8_t, 16> state{};
        std::memcpy(state.data(), in, 16);
        add_round_key(state, 0);
        for (std::size_t round = 1; round < 10; ++round) {
            sub_bytes(state);
            shift_rows(state);
            mix_columns(state);
            add_round_key(state, round);
        }
        sub_bytes(state);
        shift_rows(state);
        add_round_key(state, 10);
        std::memcpy(out, state.data(), 16);
    }

private:
    std::array<std::uint8_t, 176> round_keys_{};

    void expand_key(const std::uint8_t key[16]) {
        std::memcpy(round_keys_.data(), key, 16);
        std::array<std::uint8_t, 4> temp{};
        std::size_t generated = 16;
        std::size_t rcon_index = 0;
        while (generated < round_keys_.size()) {
            for (std::size_t i = 0; i < 4; ++i) {
                temp[i] = round_keys_[generated - 4 + i];
            }
            if ((generated % 16) == 0) {
                const std::uint8_t first = temp[0];
                temp[0] = static_cast<std::uint8_t>(
                    kAesSbox[temp[1]] ^ kAesRcon[rcon_index++]);
                temp[1] = kAesSbox[temp[2]];
                temp[2] = kAesSbox[temp[3]];
                temp[3] = kAesSbox[first];
            }
            for (std::size_t i = 0; i < 4; ++i) {
                round_keys_[generated] = static_cast<std::uint8_t>(
                    round_keys_[generated - 16] ^ temp[i]);
                ++generated;
            }
        }
    }

    void add_round_key(std::array<std::uint8_t, 16>& state,
                       std::size_t round) const {
        for (std::size_t i = 0; i < 16; ++i) {
            state[i] ^= round_keys_[round * 16 + i];
        }
    }

    static void sub_bytes(std::array<std::uint8_t, 16>& state) {
        for (auto& byte : state) {
            byte = kAesSbox[byte];
        }
    }

    static void shift_rows(std::array<std::uint8_t, 16>& state) {
        const std::array<std::uint8_t, 16> in = state;
        state[1] = in[5];
        state[5] = in[9];
        state[9] = in[13];
        state[13] = in[1];
        state[2] = in[10];
        state[6] = in[14];
        state[10] = in[2];
        state[14] = in[6];
        state[3] = in[15];
        state[7] = in[3];
        state[11] = in[7];
        state[15] = in[11];
    }

    static void mix_columns(std::array<std::uint8_t, 16>& state) {
        for (std::size_t column = 0; column < 4; ++column) {
            const std::size_t i = column * 4;
            const std::uint8_t a0 = state[i];
            const std::uint8_t a1 = state[i + 1];
            const std::uint8_t a2 = state[i + 2];
            const std::uint8_t a3 = state[i + 3];
            const std::uint8_t t =
                static_cast<std::uint8_t>(a0 ^ a1 ^ a2 ^ a3);
            state[i] ^= t ^ xtime(static_cast<std::uint8_t>(a0 ^ a1));
            state[i + 1] ^= t ^ xtime(static_cast<std::uint8_t>(a1 ^ a2));
            state[i + 2] ^= t ^ xtime(static_cast<std::uint8_t>(a2 ^ a3));
            state[i + 3] ^= t ^ xtime(static_cast<std::uint8_t>(a3 ^ a0));
        }
    }
};

void increment_counter(std::array<std::uint8_t, 16>& counter) {
    for (std::size_t i = counter.size(); i-- > 0;) {
        ++counter[i];
        if (counter[i] != 0) {
            break;
        }
    }
}

}  // namespace

Bytes sha256(ByteView data) {
    std::array<std::uint32_t, 8> state = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
    const std::uint64_t bit_length =
        static_cast<std::uint64_t>(data.size()) * 8U;

    std::size_t offset = 0;
    while (data.size() - offset >= 64) {
        sha256_transform(state, data.data() + offset);
        offset += 64;
    }

    std::array<std::uint8_t, 128> tail{};
    const std::size_t remaining = data.size() - offset;
    if (remaining > 0) {
        std::memcpy(tail.data(), data.data() + offset, remaining);
    }
    tail[remaining] = 0x80;
    const std::size_t padded =
        (remaining + 1 + 8 <= 64) ? 64 : 128;
    store_be32(tail.data() + padded - 8,
               static_cast<std::uint32_t>(bit_length >> 32U));
    store_be32(tail.data() + padded - 4,
               static_cast<std::uint32_t>(bit_length));
    sha256_transform(state, tail.data());
    if (padded == 128) {
        sha256_transform(state, tail.data() + 64);
    }

    Bytes digest(32);
    for (std::size_t i = 0; i < state.size(); ++i) {
        store_be32(digest.data() + i * 4, state[i]);
    }
    return digest;
}

Bytes hmac_sha256(ByteView key, ByteView data) {
    constexpr std::size_t block_size = 64;
    Bytes normalized_key;
    if (key.size() > block_size) {
        normalized_key = sha256(key);
    } else {
        normalized_key.assign(key.begin(), key.end());
    }
    normalized_key.resize(block_size, 0);

    Bytes inner(block_size);
    Bytes outer(block_size);
    for (std::size_t i = 0; i < block_size; ++i) {
        inner[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x36U);
        outer[i] = static_cast<std::uint8_t>(normalized_key[i] ^ 0x5cU);
    }
    if (!data.empty()) {
        inner.insert(inner.end(), data.begin(), data.end());
    }
    const Bytes inner_hash = sha256(inner);
    outer.insert(outer.end(), inner_hash.begin(), inner_hash.end());
    return sha256(outer);
}

Bytes aes_128_ctr(ByteView key, ByteView iv, ByteView input) {
    if (key.size() != 16 || iv.size() != 16) {
        return {};
    }
    std::array<std::uint8_t, 16> counter{};
    std::memcpy(counter.data(), iv.data(), counter.size());

    const Aes128 cipher(key);
    Bytes output(input.size());
    std::array<std::uint8_t, 16> key_stream{};
    std::size_t offset = 0;
    while (offset < input.size()) {
        cipher.encrypt(counter.data(), key_stream.data());
        const std::size_t chunk =
            std::min<std::size_t>(16, input.size() - offset);
        for (std::size_t i = 0; i < chunk; ++i) {
            output[offset + i] =
                static_cast<std::uint8_t>(input[offset + i] ^ key_stream[i]);
        }
        offset += chunk;
        increment_counter(counter);
    }
    return output;
}

}  // namespace mikey::crypto
