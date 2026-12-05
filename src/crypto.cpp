#include "arinc823/ams823.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <random>

namespace arinc823 {

namespace {

std::uint32_t rotate_right(std::uint32_t value, std::uint32_t bits) {
    return (value >> bits) | (value << (32u - bits));
}

class Sha256Hasher {
public:
    Sha256Hasher() { reset(); }

    void reset() {
        state_[0] = 0x6a09e667u;
        state_[1] = 0xbb67ae85u;
        state_[2] = 0x3c6ef372u;
        state_[3] = 0xa54ff53au;
        state_[4] = 0x510e527fu;
        state_[5] = 0x9b05688cu;
        state_[6] = 0x1f83d9abu;
        state_[7] = 0x5be0cd19u;
        buffer_length_ = 0;
        bit_length_ = 0;
    }

    void update(const std::uint8_t* data, std::size_t length) {
        for (std::size_t index = 0; index < length; ++index) {
            buffer_[buffer_length_++] = data[index];
            if (buffer_length_ == 64) {
                compress(buffer_);
                buffer_length_ = 0;
            }
        }
        bit_length_ += static_cast<std::uint64_t>(length) * 8u;
    }

    Bytes finalize() {
        const std::uint64_t total_bits = bit_length_;
        buffer_[buffer_length_++] = 0x80u;

        if (buffer_length_ > 56) {
            while (buffer_length_ < 64) {
                buffer_[buffer_length_++] = 0;
            }
            compress(buffer_);
            buffer_length_ = 0;
        }

        while (buffer_length_ < 56) {
            buffer_[buffer_length_++] = 0;
        }

        for (std::size_t index = 0; index < 8; ++index) {
            const std::size_t shift = 56u - index * 8u;
            buffer_[56 + index] =
                static_cast<std::uint8_t>((total_bits >> shift) & 0xffu);
        }
        compress(buffer_);

        Bytes digest(32);
        for (std::size_t index = 0; index < 8; ++index) {
            digest[index * 4] =
                static_cast<std::uint8_t>((state_[index] >> 24) & 0xffu);
            digest[index * 4 + 1] =
                static_cast<std::uint8_t>((state_[index] >> 16) & 0xffu);
            digest[index * 4 + 2] =
                static_cast<std::uint8_t>((state_[index] >> 8) & 0xffu);
            digest[index * 4 + 3] =
                static_cast<std::uint8_t>(state_[index] & 0xffu);
        }
        return digest;
    }

private:
    void compress(const std::uint8_t* block) {
        static const std::uint32_t constants[64] = {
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
            0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

        std::uint32_t words[64];
        for (std::size_t index = 0; index < 16; ++index) {
            words[index] =
                (static_cast<std::uint32_t>(block[index * 4]) << 24) |
                (static_cast<std::uint32_t>(block[index * 4 + 1]) << 16) |
                (static_cast<std::uint32_t>(block[index * 4 + 2]) << 8) |
                static_cast<std::uint32_t>(block[index * 4 + 3]);
        }
        for (std::size_t index = 16; index < 64; ++index) {
            const std::uint32_t value15 = words[index - 15];
            const std::uint32_t value2 = words[index - 2];
            const std::uint32_t sigma0 =
                rotate_right(value15, 7) ^ rotate_right(value15, 18) ^
                (value15 >> 3);
            const std::uint32_t sigma1 =
                rotate_right(value2, 17) ^ rotate_right(value2, 19) ^
                (value2 >> 10);
            words[index] = words[index - 16] + sigma0 + words[index - 7] + sigma1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];

        for (std::size_t index = 0; index < 64; ++index) {
            const std::uint32_t sigma1 =
                rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
            const std::uint32_t choose = (e & f) ^ ((~e) & g);
            const std::uint32_t first = h + sigma1 + choose + constants[index] +
                                        words[index];
            const std::uint32_t sigma0 =
                rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t second = sigma0 + majority;

            h = g;
            g = f;
            f = e;
            e = d + first;
            d = c;
            c = b;
            b = a;
            a = first + second;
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

    std::uint32_t state_[8];
    std::uint8_t buffer_[64]{};
    std::size_t buffer_length_ = 0;
    std::uint64_t bit_length_ = 0;
};

} // namespace

Bytes sha256(const Bytes& message) {
    Sha256Hasher hasher;
    if (!message.empty()) {
        hasher.update(message.data(), message.size());
    }
    return hasher.finalize();
}

Bytes hmac_sha256(const Bytes& key, const Bytes& message) {
    Bytes normalized_key = key;
    if (normalized_key.size() > 64) {
        normalized_key = sha256(normalized_key);
    }
    normalized_key.resize(64, 0);

    Bytes inner_pad(64);
    Bytes outer_pad(64);
    for (std::size_t index = 0; index < 64; ++index) {
        inner_pad[index] = static_cast<std::uint8_t>(normalized_key[index] ^ 0x36);
        outer_pad[index] = static_cast<std::uint8_t>(normalized_key[index] ^ 0x5c);
    }

    Sha256Hasher inner;
    inner.update(inner_pad.data(), inner_pad.size());
    if (!message.empty()) {
        inner.update(message.data(), message.size());
    }
    const Bytes inner_digest = inner.finalize();

    Sha256Hasher outer;
    outer.update(outer_pad.data(), outer_pad.size());
    outer.update(inner_digest.data(), inner_digest.size());
    return outer.finalize();
}

Bytes hkdf_sha256(const Bytes& input_key_material, const Bytes& salt,
                  const Bytes& info, std::size_t output_length) {
    if (output_length == 0 || output_length > 255u * 32u) {
        return {};
    }

    Bytes extract_salt = salt;
    if (extract_salt.empty()) {
        extract_salt.assign(32, 0);
    }
    const Bytes pseudorandom_key = hmac_sha256(extract_salt, input_key_material);

    Bytes output;
    output.reserve(output_length);
    Bytes previous_block;
    std::uint8_t counter = 1;

    while (output.size() < output_length) {
        Bytes block_input = previous_block;
        block_input.insert(block_input.end(), info.begin(), info.end());
        block_input.push_back(counter);

        previous_block = hmac_sha256(pseudorandom_key, block_input);
        const std::size_t take =
            std::min(previous_block.size(), output_length - output.size());
        output.insert(output.end(), previous_block.begin(),
                      previous_block.begin() + static_cast<std::ptrdiff_t>(take));
        ++counter;
    }
    return output;
}

bool constant_time_equal(const Bytes& left, const Bytes& right) {
    if (left.size() != right.size()) {
        return false;
    }
    std::uint8_t difference = 0;
    for (std::size_t index = 0; index < left.size(); ++index) {
        difference = static_cast<std::uint8_t>(
            difference | static_cast<std::uint8_t>(left[index] ^ right[index]));
    }
    return difference == 0;
}

Bytes random_bytes(std::size_t length) {
    Bytes result(length);
    if (length == 0) {
        return result;
    }

    std::random_device random_device;
    std::mt19937_64 generator(random_device());
    std::uniform_int_distribution<std::uint64_t> distribution;

    for (std::size_t offset = 0; offset < length;) {
        const std::uint64_t value = distribution(generator);
        const std::size_t chunk = std::min<std::size_t>(8, length - offset);
        std::memcpy(result.data() + offset, &value, chunk);
        offset += chunk;
    }
    return result;
}

void secure_erase(Bytes& secret) {
    if (secret.empty()) {
        return;
    }
    volatile std::uint8_t* pointer = secret.data();
    for (std::size_t index = 0; index < secret.size(); ++index) {
        pointer[index] = 0;
    }
    secret.clear();
}

std::int64_t system_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

} // namespace arinc823
