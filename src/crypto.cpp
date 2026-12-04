#include "eapfast/crypto.hpp"

#include <algorithm>
#include <array>
#include <cstring>

namespace eapfast::crypto {
namespace {

constexpr std::uint32_t sha256_initial[8] = {
    0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
    0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};

constexpr std::uint32_t sha256_constants[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
    0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
    0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
    0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
    0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

inline std::uint32_t rotate_right(std::uint32_t value, unsigned int count) {
    return (value >> count) | (value << (32U - count));
}

class Sha256 {
public:
    Sha256() { std::copy(std::begin(sha256_initial), std::end(sha256_initial),
                         std::begin(state_)); }

    void update(const std::uint8_t* data, std::size_t size) {
        total_bytes_ += size;
        while (size > 0) {
            const std::size_t take = std::min<std::size_t>(64 - used_, size);
            std::copy(data, data + take, buffer_ + used_);
            used_ += take;
            data += take;
            size -= take;
            if (used_ == 64) {
                transform(buffer_);
                used_ = 0;
            }
        }
    }

    Bytes finish() {
        const std::uint64_t total_bits = total_bytes_ * 8U;
        std::uint8_t padding[128] = {};
        padding[0] = 0x80U;
        const std::size_t padding_size =
            (used_ < 56) ? (56 - used_) : (120 - used_);
        update(padding, padding_size);
        const auto encoded_bits = big_endian_u64(total_bits);
        update(encoded_bits.data(), encoded_bits.size());

        Bytes output(32);
        for (std::size_t i = 0; i < state_.size(); ++i) {
            output[i * 4 + 0] = static_cast<std::uint8_t>(state_[i] >> 24U);
            output[i * 4 + 1] = static_cast<std::uint8_t>(state_[i] >> 16U);
            output[i * 4 + 2] = static_cast<std::uint8_t>(state_[i] >> 8U);
            output[i * 4 + 3] = static_cast<std::uint8_t>(state_[i]);
        }
        return output;
    }

private:
    static std::array<std::uint8_t, 8> big_endian_u64(std::uint64_t value) {
        std::array<std::uint8_t, 8> output{};
        for (std::size_t i = 0; i < output.size(); ++i) {
            output[i] = static_cast<std::uint8_t>(
                value >> (56U - static_cast<unsigned int>(i * 8U)));
        }
        return output;
    }

    void transform(const std::uint8_t* block) {
        std::uint32_t words[64] = {};
        for (std::size_t i = 0; i < 16; ++i) {
            words[i] = (static_cast<std::uint32_t>(block[i * 4 + 0]) << 24U) |
                       (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16U) |
                       (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8U) |
                       static_cast<std::uint32_t>(block[i * 4 + 3]);
        }
        for (std::size_t i = 16; i < 64; ++i) {
            const std::uint32_t s0 =
                rotate_right(words[i - 15], 7) ^
                rotate_right(words[i - 15], 18) ^ (words[i - 15] >> 3U);
            const std::uint32_t s1 =
                rotate_right(words[i - 2], 17) ^
                rotate_right(words[i - 2], 19) ^ (words[i - 2] >> 10U);
            words[i] = words[i - 16] + s0 + words[i - 7] + s1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];

        for (std::size_t i = 0; i < 64; ++i) {
            const std::uint32_t sum1 =
                rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
            const std::uint32_t choose = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 =
                h + sum1 + choose + sha256_constants[i] + words[i];
            const std::uint32_t sum0 =
                rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = sum0 + majority;

            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::array<std::uint32_t, 8> state_{};
    std::uint8_t buffer_[64] = {};
    std::size_t used_ = 0;
    std::uint64_t total_bytes_ = 0;
};

void require_size(ByteSpan value, std::size_t expected, const char* name) {
    if (value.size() != expected) {
        throw Error(ErrorCode::invalid_argument,
                    std::string(name) + " has an invalid size");
    }
}

// AES-128 block cipher, used only as the GCM primitive.
class Aes128 {
public:
    explicit Aes128(ByteSpan key) {
        require_size(key, 16, "AES-128 key");
        std::copy(key.data(), key.data() + 16, round_key_);
        expand_key();
    }

    void encrypt_block(const std::uint8_t input[16], std::uint8_t output[16]) const {
        std::uint8_t state[16];
        std::copy(input, input + 16, state);
        add_round_key(state, 0);
        for (unsigned int round = 1; round < 10; ++round) {
            sub_bytes(state);
            shift_rows(state);
            mix_columns(state);
            add_round_key(state, round);
        }
        sub_bytes(state);
        shift_rows(state);
        add_round_key(state, 10);
        std::copy(state, state + 16, output);
    }

private:
    static std::uint8_t xtime(std::uint8_t value) {
        return static_cast<std::uint8_t>(
            (static_cast<unsigned int>(value) << 1U) ^
                                         (static_cast<std::uint8_t>(value >> 7U) *
                                          0x1bU));
    }

    static std::uint8_t multiply(std::uint8_t a, std::uint8_t b) {
        std::uint8_t result = 0;
        for (unsigned int i = 0; i < 8; ++i) {
            if ((b >> i) & 1U) {
                result ^= a;
            }
            a = xtime(a);
        }
        return result;
    }

    static void sub_bytes(std::uint8_t state[16]) {
        for (std::size_t i = 0; i < 16; ++i) {
            state[i] = aes_sbox[state[i]];
        }
    }

    static void shift_rows(std::uint8_t state[16]) {
        const std::uint8_t original[16] = {
            state[0], state[1], state[2], state[3],
            state[4], state[5], state[6], state[7],
            state[8], state[9], state[10], state[11],
            state[12], state[13], state[14], state[15]};

        for (std::size_t row = 0; row < 4; ++row) {
            for (std::size_t column = 0; column < 4; ++column) {
                state[row + 4 * column] =
                    original[row + 4 * ((column + row) % 4)];
            }
        }
    }

    static void mix_columns(std::uint8_t state[16]) {
        for (std::size_t column = 0; column < 4; ++column) {
            std::uint8_t* values = state + 4 * column;
            const std::uint8_t a0 = values[0];
            const std::uint8_t a1 = values[1];
            const std::uint8_t a2 = values[2];
            const std::uint8_t a3 = values[3];
            values[0] = static_cast<std::uint8_t>(
                multiply(a0, 2) ^ multiply(a1, 3) ^ a2 ^ a3);
            values[1] = static_cast<std::uint8_t>(
                a0 ^ multiply(a1, 2) ^ multiply(a2, 3) ^ a3);
            values[2] = static_cast<std::uint8_t>(
                a0 ^ a1 ^ multiply(a2, 2) ^ multiply(a3, 3));
            values[3] = static_cast<std::uint8_t>(
                multiply(a0, 3) ^ a1 ^ a2 ^ multiply(a3, 2));
        }
    }

    void expand_key() {
        static constexpr std::uint8_t rcon[10] = {
            0x01U, 0x02U, 0x04U, 0x08U, 0x10U,
            0x20U, 0x40U, 0x80U, 0x1bU, 0x36U};

        std::size_t generated = 16;
        std::size_t round = 0;
        while (generated < sizeof(round_key_)) {
            std::uint8_t temp[4] = {
                round_key_[generated - 4], round_key_[generated - 3],
                round_key_[generated - 2], round_key_[generated - 1]};

            if (generated % 16 == 0) {
                const std::uint8_t first = temp[0];
                temp[0] = static_cast<std::uint8_t>(aes_sbox[temp[1]] ^ rcon[round]);
                temp[1] = aes_sbox[temp[2]];
                temp[2] = aes_sbox[temp[3]];
                temp[3] = aes_sbox[first];
                ++round;
            }

            for (std::size_t i = 0; i < 4; ++i) {
                round_key_[generated] =
                    static_cast<std::uint8_t>(round_key_[generated - 16] ^ temp[i]);
                ++generated;
            }
        }
    }

    void add_round_key(std::uint8_t state[16], std::size_t round) const {
        for (std::size_t i = 0; i < 16; ++i) {
            state[i] ^= round_key_[round * 16 + i];
        }
    }

    std::uint8_t round_key_[176] = {};

    static constexpr std::uint8_t aes_sbox[256] = {
        0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5,
        0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
        0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
        0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
        0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc,
        0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
        0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a,
        0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
        0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
        0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
        0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b,
        0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
        0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85,
        0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
        0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
        0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
        0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17,
        0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
        0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88,
        0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
        0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
        0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
        0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9,
        0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
        0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6,
        0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
        0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
        0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
        0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94,
        0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
        0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68,
        0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};
};

void ghash_block(std::uint8_t y[16], const std::uint8_t h[16],
                 const std::uint8_t block[16]) {
    for (std::size_t i = 0; i < 16; ++i) {
        y[i] ^= block[i];
    }

    std::uint8_t product[16] = {};
    std::uint8_t value[16];
    std::copy(h, h + 16, value);

    for (std::size_t bit = 0; bit < 128; ++bit) {
        const std::uint8_t mask =
            static_cast<std::uint8_t>(y[bit / 8] >> (7 - (bit % 8)));
        if (mask & 1U) {
            for (std::size_t i = 0; i < 16; ++i) {
                product[i] ^= value[i];
            }
        }

        const bool low_bit = (value[15] & 1U) != 0;
        for (std::size_t i = 15; i > 0; --i) {
            value[i] =
                static_cast<std::uint8_t>((value[i] >> 1U) |
                                          (value[i - 1] << 7U));
        }
        value[0] >>= 1U;
        if (low_bit) {
            value[0] ^= 0xe1U;
        }
    }

    std::copy(product, product + 16, y);
}

void ghash_data(std::uint8_t y[16], const std::uint8_t h[16], ByteSpan data) {
    std::size_t offset = 0;
    while (offset + 16 <= data.size()) {
        ghash_block(y, h, data.data() + offset);
        offset += 16;
    }

    if (offset < data.size()) {
        std::uint8_t block[16] = {};
        std::copy(data.data() + offset, data.data() + data.size(), block);
        ghash_block(y, h, block);
    }
}

std::array<std::uint8_t, 16> ghash(ByteSpan aad, ByteSpan ciphertext,
                                   const std::uint8_t h[16]) {
    std::uint8_t y[16] = {};
    ghash_data(y, h, aad);
    ghash_data(y, h, ciphertext);

    std::uint8_t lengths[16] = {};
    const std::uint64_t aad_bits = static_cast<std::uint64_t>(aad.size()) * 8U;
    const std::uint64_t ciphertext_bits =
        static_cast<std::uint64_t>(ciphertext.size()) * 8U;
    for (std::size_t i = 0; i < 8; ++i) {
        lengths[i] = static_cast<std::uint8_t>(
            aad_bits >> (56U - static_cast<unsigned int>(i * 8U)));
        lengths[8 + i] = static_cast<std::uint8_t>(
            ciphertext_bits >> (56U - static_cast<unsigned int>(i * 8U)));
    }
    ghash_block(y, h, lengths);

    std::array<std::uint8_t, 16> result{};
    std::copy(y, y + 16, result.begin());
    return result;
}

void gcm_counter_encrypt(const Aes128& cipher, const std::uint8_t j0[16],
                         ByteSpan input, Bytes& output) {
    output.resize(input.size());
    std::uint8_t counter[16];
    std::copy(j0, j0 + 16, counter);

    for (std::size_t offset = 0; offset < input.size(); offset += 16) {
        std::uint32_t low = 0;
        for (std::size_t i = 12; i < 16; ++i) {
            low = (low << 8U) | counter[i];
        }
        ++low;
        for (std::size_t i = 15; i >= 12; --i) {
            counter[i] = static_cast<std::uint8_t>(low & 0xffU);
            low >>= 8U;
        }

        std::uint8_t stream[16];
        cipher.encrypt_block(counter, stream);
        const std::size_t take = std::min<std::size_t>(16, input.size() - offset);
        for (std::size_t i = 0; i < take; ++i) {
            output[offset + i] =
                static_cast<std::uint8_t>(input.data()[offset + i] ^ stream[i]);
        }
    }
}

std::array<std::uint8_t, 16> make_j0(ByteSpan nonce) {
    std::array<std::uint8_t, 16> j0{};
    std::copy(nonce.data(), nonce.data() + 12, j0.begin());
    j0[15] = 1;
    return j0;
}

Bytes hmac_sha256_from_block(ByteSpan key, ByteSpan data) {
    Bytes key_bytes;
    if (key.size() > 64) {
        key_bytes = sha256(key);
    } else if (!key.empty()) {
        key_bytes.assign(key.data(), key.data() + key.size());
    }
    key_bytes.resize(64, 0);

    Bytes inner_key(64);
    Bytes outer_key(64);
    for (std::size_t i = 0; i < 64; ++i) {
        inner_key[i] = static_cast<std::uint8_t>(key_bytes[i] ^ 0x36U);
        outer_key[i] = static_cast<std::uint8_t>(key_bytes[i] ^ 0x5cU);
    }

    Sha256 inner;
    inner.update(inner_key.data(), inner_key.size());
    inner.update(data.data(), data.size());
    Bytes inner_result = inner.finish();

    Sha256 outer;
    outer.update(outer_key.data(), outer_key.size());
    outer.update(inner_result.data(), inner_result.size());
    return outer.finish();
}

}  // namespace

Bytes sha256(ByteSpan data) {
    Sha256 hash;
    hash.update(data.data(), data.size());
    return hash.finish();
}

Bytes hmac_sha256(ByteSpan key, ByteSpan data) {
    return hmac_sha256_from_block(key, data);
}

Bytes tls_prf_sha256(ByteSpan secret, ByteSpan label, ByteSpan seed,
                    std::size_t output_size) {
    const Bytes label_seed = concat({label, seed});
    Bytes a = hmac_sha256(secret, label_seed);
    Bytes output;
    output.reserve(output_size);

    while (output.size() < output_size) {
        const Bytes block = hmac_sha256(secret, concat({a, label_seed}));
        const std::size_t take =
            std::min<std::size_t>(block.size(), output_size - output.size());
        output.insert(output.end(), block.begin(),
                      block.begin() +
                          static_cast<Bytes::difference_type>(take));
        a = hmac_sha256(secret, a);
    }
    return output;
}

Bytes t_prf_sha256(ByteSpan key, ByteSpan label, ByteSpan seed,
                  std::size_t output_size) {
    if (output_size > 0xffffU) {
        throw Error(ErrorCode::invalid_argument,
                    "T-PRF output exceeds the encoded length field");
    }

    Bytes encoded_length(2);
    encoded_length[0] = static_cast<std::uint8_t>(output_size >> 8U);
    encoded_length[1] = static_cast<std::uint8_t>(output_size & 0xffU);
    const Bytes label_seed_length =
        concat({label, seed, ByteSpan(encoded_length)});

    Bytes a = hmac_sha256(key, label_seed_length);
    Bytes output;
    output.reserve(output_size);

    while (output.size() < output_size) {
        const Bytes block =
            hmac_sha256(key, concat({a, label_seed_length}));
        const std::size_t take =
            std::min<std::size_t>(block.size(), output_size - output.size());
        output.insert(output.end(), block.begin(),
                      block.begin() +
                          static_cast<Bytes::difference_type>(take));
        a = hmac_sha256(key, a);
    }
    return output;
}

AeadResult aes_128_gcm_encrypt(ByteSpan key, ByteSpan nonce, ByteSpan plaintext,
                               ByteSpan aad) {
    require_size(key, 16, "AES-128 key");
    require_size(nonce, 12, "GCM nonce");

    const Aes128 cipher(key);
    std::uint8_t h[16];
    std::uint8_t zero[16] = {};
    cipher.encrypt_block(zero, h);

    Bytes ciphertext;
    const auto j0 = make_j0(nonce);
    gcm_counter_encrypt(cipher, j0.data(), plaintext, ciphertext);

    const auto digest = ghash(aad, ByteSpan(ciphertext), h);
    std::uint8_t encrypted_j0[16];
    cipher.encrypt_block(j0.data(), encrypted_j0);

    AeadResult result;
    result.ciphertext = std::move(ciphertext);
    result.tag.resize(16);
    for (std::size_t i = 0; i < 16; ++i) {
        result.tag[i] =
            static_cast<std::uint8_t>(digest[i] ^ encrypted_j0[i]);
    }
    return result;
}

bool aes_128_gcm_decrypt(ByteSpan key, ByteSpan nonce, ByteSpan ciphertext,
                         ByteSpan tag, ByteSpan aad, Bytes& plaintext) {
    require_size(key, 16, "AES-128 key");
    require_size(nonce, 12, "GCM nonce");
    require_size(tag, 16, "GCM authentication tag");

    const Aes128 cipher(key);
    std::uint8_t h[16];
    std::uint8_t zero[16] = {};
    cipher.encrypt_block(zero, h);

    const auto digest = ghash(aad, ciphertext, h);
    const auto j0 = make_j0(nonce);
    std::uint8_t encrypted_j0[16];
    cipher.encrypt_block(j0.data(), encrypted_j0);
    std::array<std::uint8_t, 16> expected{};
    for (std::size_t i = 0; i < 16; ++i) {
        expected[i] =
            static_cast<std::uint8_t>(digest[i] ^ encrypted_j0[i]);
    }

    if (!constant_time_equal(ByteSpan(expected), tag)) {
        secure_wipe(plaintext);
        return false;
    }

    gcm_counter_encrypt(cipher, j0.data(), ciphertext, plaintext);
    return true;
}

}  // namespace eapfast::crypto
