#include "jpake/sha256.hpp"

#include "jpake/error.hpp"

#include <algorithm>
#include <cstring>

namespace jpake {

namespace {

constexpr std::array<std::uint32_t, 64> kRoundConstants = {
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

std::uint32_t rotate_right(std::uint32_t value, unsigned int distance) {
    return (value >> distance) | (value << (32U - distance));
}

std::uint32_t load_be32(const std::uint8_t* pointer) {
    return (static_cast<std::uint32_t>(pointer[0]) << 24) |
           (static_cast<std::uint32_t>(pointer[1]) << 16) |
           (static_cast<std::uint32_t>(pointer[2]) << 8) |
           static_cast<std::uint32_t>(pointer[3]);
}

void store_be32(std::uint8_t* pointer, std::uint32_t value) {
    pointer[0] = static_cast<std::uint8_t>(value >> 24);
    pointer[1] = static_cast<std::uint8_t>(value >> 16);
    pointer[2] = static_cast<std::uint8_t>(value >> 8);
    pointer[3] = static_cast<std::uint8_t>(value);
}

}  // namespace

Sha256::Sha256() {
    state_ = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
              0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
}

void Sha256::update(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr && size != 0) {
        throw JpakeError(ErrorCode::InvalidArgument, "null SHA-256 input");
    }
    if (finalized_) {
        throw JpakeError(ErrorCode::InvalidState, "SHA-256 stream already finalized");
    }

    total_length_ += static_cast<std::uint64_t>(size);
    std::size_t offset = 0;
    if (buffer_length_ != 0) {
        const std::size_t needed = 64U - buffer_length_;
        const std::size_t copied = std::min(size, needed);
        std::memcpy(buffer_.data() + buffer_length_, data + offset, copied);
        buffer_length_ += copied;
        offset += copied;
        if (buffer_length_ == 64U) {
            process_block(buffer_.data());
            buffer_length_ = 0;
        }
    }

    while (offset + 64U <= size) {
        process_block(data + offset);
        offset += 64U;
    }

    if (offset < size) {
        const std::size_t remaining = size - offset;
        std::memcpy(buffer_.data(), data + offset, remaining);
        buffer_length_ = remaining;
    }
}

void Sha256::update(const Bytes& data) {
    update(data.data(), data.size());
}

void Sha256::update(std::string_view data) {
    update(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
}

Sha256Digest Sha256::finalize() {
    if (finalized_) {
        throw JpakeError(ErrorCode::InvalidState, "SHA-256 digest already finalized");
    }
    finalized_ = true;

    const std::uint64_t bit_length = total_length_ * 8U;
    buffer_[buffer_length_++] = 0x80U;

    if (buffer_length_ > 56U) {
        while (buffer_length_ < 64U) {
            buffer_[buffer_length_++] = 0;
        }
        process_block(buffer_.data());
        buffer_length_ = 0;
    }

    while (buffer_length_ < 56U) {
        buffer_[buffer_length_++] = 0;
    }

    for (unsigned int i = 0; i < 8U; ++i) {
        buffer_[56U + i] =
            static_cast<std::uint8_t>((bit_length >> (56 - 8 * i)) & 0xffU);
    }
    process_block(buffer_.data());

    Sha256Digest digest{};
    for (unsigned int i = 0; i < 8U; ++i) {
        store_be32(digest.data() + 4U * i, state_[i]);
    }
    secure_zero(buffer_.data(), buffer_.size());
    return digest;
}

Sha256Digest Sha256::digest(const std::uint8_t* data, std::size_t size) {
    Sha256 hasher;
    hasher.update(data, size);
    return hasher.finalize();
}

Sha256Digest Sha256::digest(const Bytes& data) {
    return digest(data.data(), data.size());
}

Sha256Digest Sha256::digest(std::string_view data) {
    return digest(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
}

void Sha256::process_block(const std::uint8_t* block) {
    std::array<std::uint32_t, 64> words{};
    for (unsigned int i = 0; i < 16U; ++i) {
        words[i] = load_be32(block + 4U * i);
    }
    for (unsigned int i = 16U; i < 64U; ++i) {
        const std::uint32_t x = words[i - 15U];
        const std::uint32_t y = words[i - 2U];
        const std::uint32_t s0 = rotate_right(x, 7U) ^ rotate_right(x, 18U) ^ (x >> 3);
        const std::uint32_t s1 = rotate_right(y, 17U) ^ rotate_right(y, 19U) ^ (y >> 10);
        words[i] = words[i - 16U] + s0 + words[i - 7U] + s1;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (unsigned int i = 0; i < 64U; ++i) {
        const std::uint32_t s1 = rotate_right(e, 6U) ^ rotate_right(e, 11U) ^
                                 rotate_right(e, 25U);
        const std::uint32_t choice = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 = h + s1 + choice + kRoundConstants[i] + words[i];
        const std::uint32_t s0 = rotate_right(a, 2U) ^ rotate_right(a, 13U) ^
                                 rotate_right(a, 22U);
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

    state_[0] += a;
    state_[1] += b;
    state_[2] += c;
    state_[3] += d;
    state_[4] += e;
    state_[5] += f;
    state_[6] += g;
    state_[7] += h;
}

HmacSha256Tag hmac_sha256(const std::uint8_t* key, std::size_t key_size,
                           const std::uint8_t* message, std::size_t message_size) {
    constexpr std::size_t kBlockSize = 64U;
    Bytes normalized_key(kBlockSize, 0);
    if (key_size > kBlockSize) {
        const Sha256Digest key_digest = Sha256::digest(key, key_size);
        std::memcpy(normalized_key.data(), key_digest.data(), key_digest.size());
        secure_zero(const_cast<std::uint8_t*>(key_digest.data()), key_digest.size());
    } else if (key_size != 0 && key != nullptr) {
        std::memcpy(normalized_key.data(), key, key_size);
    }

    Bytes inner_pad(kBlockSize, 0);
    Bytes outer_pad(kBlockSize, 0);
    for (std::size_t i = 0; i < kBlockSize; ++i) {
        inner_pad[i] = normalized_key[i] ^ 0x36U;
        outer_pad[i] = normalized_key[i] ^ 0x5cU;
    }
    secure_zero(normalized_key.data(), normalized_key.size());

    Sha256 inner;
    inner.update(inner_pad.data(), inner_pad.size());
    inner.update(message, message_size);
    const Sha256Digest inner_digest = inner.finalize();
    secure_zero(inner_pad.data(), inner_pad.size());

    Sha256 outer;
    outer.update(outer_pad.data(), outer_pad.size());
    outer.update(inner_digest.data(), inner_digest.size());
    const HmacSha256Tag tag = outer.finalize();
    secure_zero(outer_pad.data(), outer_pad.size());
    secure_zero(const_cast<std::uint8_t*>(inner_digest.data()), inner_digest.size());
    return tag;
}

HmacSha256Tag hmac_sha256(const Bytes& key, const Bytes& message) {
    return hmac_sha256(key.data(), key.size(), message.data(), message.size());
}

HmacSha256Tag hmac_sha256(const Sha256Digest& key, const Bytes& message) {
    return hmac_sha256(key.data(), key.size(), message.data(), message.size());
}

bool constant_time_equal(const std::uint8_t* left, const std::uint8_t* right,
                        std::size_t size) {
    if (left == nullptr || right == nullptr) {
        return false;
    }
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < size; ++i) {
        difference |= static_cast<std::uint8_t>(left[i] ^ right[i]);
    }
    return difference == 0;
}

bool constant_time_equal(const Bytes& left, const Bytes& right) {
    if (left.size() != right.size()) {
        return false;
    }
    return constant_time_equal(left.data(), right.data(), left.size());
}

bool constant_time_equal(const Sha256Digest& left, const Sha256Digest& right) {
    return constant_time_equal(left.data(), right.data(), left.size());
}

void secure_zero(void* data, std::size_t size) {
    if (data == nullptr || size == 0) {
        return;
    }
    volatile std::uint8_t* pointer = static_cast<volatile std::uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) {
        pointer[i] = 0;
    }
}

Bytes to_bytes(const Sha256Digest& digest) {
    return Bytes(digest.begin(), digest.end());
}

}  // namespace jpake
