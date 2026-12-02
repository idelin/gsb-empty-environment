#include "lmp/sha256.hpp"

#include <cstring>

namespace lmp {

namespace {

constexpr uint32_t kK[64] = {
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
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

inline uint32_t rotr(uint32_t value, uint32_t bits) {
    return (value >> bits) | (value << (32U - bits));
}

inline uint32_t loadBe32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline void storeBe32(uint8_t* p, uint32_t value) {
    p[0] = static_cast<uint8_t>((value >> 24) & 0xFFU);
    p[1] = static_cast<uint8_t>((value >> 16) & 0xFFU);
    p[2] = static_cast<uint8_t>((value >> 8) & 0xFFU);
    p[3] = static_cast<uint8_t>(value & 0xFFU);
}

inline void storeBe64(uint8_t* p, uint64_t value) {
    for (int i = 0; i < 8; ++i) {
        const unsigned shift = static_cast<unsigned>(56 - 8 * i);
        p[i] = static_cast<uint8_t>((value >> shift) & 0xFFU);
    }
}

} // namespace

Sha256::Sha256() : bit_length_(0), buffer_len_(0), finalized_(false) {
    state_[0] = 0x6a09e667U;
    state_[1] = 0xbb67ae85U;
    state_[2] = 0x3c6ef372U;
    state_[3] = 0xa54ff53aU;
    state_[4] = 0x510e527fU;
    state_[5] = 0x9b05688cU;
    state_[6] = 0x1f83d9abU;
    state_[7] = 0x5be0cd19U;
    std::memset(buffer_, 0, sizeof(buffer_));
}

void Sha256::compress(const uint8_t* block) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
        w[i] = loadBe32(block + static_cast<std::size_t>(i) * 4U);
    }
    for (int i = 16; i < 64; ++i) {
        const uint32_t x = w[i - 15];
        const uint32_t y = w[i - 2];
        const uint32_t s0 = rotr(x, 7U) ^ rotr(x, 18U) ^ (x >> 3U);
        const uint32_t s1 = rotr(y, 17U) ^ rotr(y, 19U) ^ (y >> 10U);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = state_[0];
    uint32_t b = state_[1];
    uint32_t c = state_[2];
    uint32_t d = state_[3];
    uint32_t e = state_[4];
    uint32_t f = state_[5];
    uint32_t g = state_[6];
    uint32_t h = state_[7];

    for (int i = 0; i < 64; ++i) {
        const uint32_t s1 = rotr(e, 6U) ^ rotr(e, 11U) ^ rotr(e, 25U);
        const uint32_t ch = (e & f) ^ ((~e) & g);
        const uint32_t temp1 = h + s1 + ch + kK[i] + w[i];
        const uint32_t s0 = rotr(a, 2U) ^ rotr(a, 13U) ^ rotr(a, 22U);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = s0 + maj;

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

void Sha256::update(const uint8_t* data, std::size_t len) {
    if (data == nullptr || len == 0) {
        return;
    }
    finalized_ = false;
    bit_length_ += static_cast<uint64_t>(len) * 8ULL;

    std::size_t offset = 0;
    if (buffer_len_ != 0) {
        const std::size_t need = kSha256BlockSize - buffer_len_;
        const std::size_t take = len < need ? len : need;
        std::memcpy(buffer_ + buffer_len_, data + offset, take);
        buffer_len_ += take;
        offset += take;
        if (buffer_len_ == kSha256BlockSize) {
            compress(buffer_);
            buffer_len_ = 0;
        }
    }

    while (offset + kSha256BlockSize <= len) {
        compress(data + offset);
        offset += kSha256BlockSize;
    }

    if (offset < len) {
        const std::size_t remain = len - offset;
        std::memcpy(buffer_, data + offset, remain);
        buffer_len_ = remain;
    }
}

void Sha256::update(const std::vector<uint8_t>& data) {
    update(data.data(), data.size());
}

Sha256Digest Sha256::finalize() {
    if (finalized_) {
        return Sha256Digest{};
    }
    finalized_ = true;

    const uint64_t total_bits = bit_length_;
    buffer_[buffer_len_] = 0x80U;
    buffer_len_ += 1;

    if (buffer_len_ > 56U) {
        while (buffer_len_ < kSha256BlockSize) {
            buffer_[buffer_len_] = 0U;
            buffer_len_ += 1;
        }
        compress(buffer_);
        buffer_len_ = 0;
    }

    while (buffer_len_ < 56U) {
        buffer_[buffer_len_] = 0U;
        buffer_len_ += 1;
    }
    storeBe64(buffer_ + 56, total_bits);
    compress(buffer_);

    Sha256Digest digest{};
    for (int i = 0; i < 8; ++i) {
        storeBe32(digest.data() + static_cast<std::size_t>(i) * 4U, state_[i]);
    }
    return digest;
}

Sha256Digest Sha256::hash(const uint8_t* data, std::size_t len) {
    Sha256 sha;
    sha.update(data, len);
    return sha.finalize();
}

Sha256Digest Sha256::hash(const std::vector<uint8_t>& data) {
    return hash(data.data(), data.size());
}

Sha256Digest hmacSha256(const uint8_t* key, std::size_t key_len,
                        const uint8_t* message, std::size_t message_len) {
    uint8_t key_block[kSha256BlockSize];
    std::memset(key_block, 0, sizeof(key_block));

    if (key_len > kSha256BlockSize) {
        const Sha256Digest hashed = Sha256::hash(key, key_len);
        std::memcpy(key_block, hashed.data(), kSha256DigestSize);
    } else if (key_len != 0 && key != nullptr) {
        std::memcpy(key_block, key, key_len);
    }

    uint8_t ipad[kSha256BlockSize];
    uint8_t opad[kSha256BlockSize];
    for (std::size_t i = 0; i < kSha256BlockSize; ++i) {
        ipad[i] = static_cast<uint8_t>(key_block[i] ^ 0x36U);
        opad[i] = static_cast<uint8_t>(key_block[i] ^ 0x5CU);
    }

    Sha256 inner;
    inner.update(ipad, sizeof(ipad));
    inner.update(message, message_len);
    const Sha256Digest inner_digest = inner.finalize();

    Sha256 outer;
    outer.update(opad, sizeof(opad));
    outer.update(inner_digest.data(), inner_digest.size());
    return outer.finalize();
}

Sha256Digest hmacSha256(const std::vector<uint8_t>& key,
                        const std::vector<uint8_t>& message) {
    return hmacSha256(key.data(), key.size(), message.data(), message.size());
}

bool constantTimeEqual(const uint8_t* lhs, const uint8_t* rhs, std::size_t len) {
    if (lhs == nullptr || rhs == nullptr) {
        return false;
    }
    uint8_t diff = 0U;
    for (std::size_t i = 0; i < len; ++i) {
        diff = static_cast<uint8_t>(diff | static_cast<uint8_t>(lhs[i] ^ rhs[i]));
    }
    return diff == 0U;
}

std::string toHex(const uint8_t* data, std::size_t len) {
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    out.resize(len * 2U);
    for (std::size_t i = 0; i < len; ++i) {
        out[i * 2U] = kDigits[(data[i] >> 4) & 0x0FU];
        out[i * 2U + 1U] = kDigits[data[i] & 0x0FU];
    }
    return out;
}

std::string toHex(const Sha256Digest& digest) {
    return toHex(digest.data(), digest.size());
}

} // namespace lmp
