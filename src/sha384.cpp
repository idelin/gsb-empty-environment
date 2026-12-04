#include "rot_verify/sha384.hpp"

#include <cstring>

namespace rot_verify {
namespace {

constexpr uint64_t kRoundConstants[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL,
    0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL,
    0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL,
    0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL,
    0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL,
    0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL,
    0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL,
    0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL,
    0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL,
    0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL,
    0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL,
    0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL,
    0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL,
    0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL,
    0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL,
    0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL,
    0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL,
    0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL,
    0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL,
    0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL,
    0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

constexpr uint64_t rotr64(uint64_t value, unsigned int shift) noexcept {
    return (value >> shift) | (value << (64 - shift));
}

void store_be64(uint8_t* destination, uint64_t value) noexcept {
    for (int i = 7; i >= 0; --i) {
        destination[i] = static_cast<uint8_t>(value & 0xffu);
        value >>= 8;
    }
}

}  // namespace

Sha384::Sha384() {
    state_[0] = 0xcbbb9d5dc1059ed8ULL;
    state_[1] = 0x629a292a367cd507ULL;
    state_[2] = 0x9159015a3070dd17ULL;
    state_[3] = 0x152fecd8f70e5939ULL;
    state_[4] = 0x67332667ffc00b31ULL;
    state_[5] = 0x8eb44a8768581511ULL;
    state_[6] = 0xdb0c2e0d64f98fa7ULL;
    state_[7] = 0x47b5481dbefa4fa4ULL;
}

void Sha384::update(const uint8_t* data, std::size_t length) {
    if (data == nullptr || length == 0 || finalized_) {
        return;
    }
    total_length_ += length;

    if (buffer_length_ > 0) {
        const std::size_t needed = 128 - buffer_length_;
        const std::size_t copied = length < needed ? length : needed;
        std::memcpy(buffer_ + buffer_length_, data, copied);
        buffer_length_ += copied;
        data += copied;
        length -= copied;
        if (buffer_length_ == 128) {
            compress_block(buffer_);
            buffer_length_ = 0;
        }
    }

    while (length >= 128) {
        compress_block(data);
        data += 128;
        length -= 128;
    }

    if (length > 0) {
        std::memcpy(buffer_, data, length);
        buffer_length_ = length;
    }
}

void Sha384::update(ByteSpan data) {
    update(data.data(), data.size());
}

void Sha384::compress_block(const uint8_t block[128]) {
    uint64_t words[80];
    for (unsigned int i = 0; i < 16; ++i) {
        words[i] = (static_cast<uint64_t>(block[i * 8]) << 56) |
                   (static_cast<uint64_t>(block[i * 8 + 1]) << 48) |
                   (static_cast<uint64_t>(block[i * 8 + 2]) << 40) |
                   (static_cast<uint64_t>(block[i * 8 + 3]) << 32) |
                   (static_cast<uint64_t>(block[i * 8 + 4]) << 24) |
                   (static_cast<uint64_t>(block[i * 8 + 5]) << 16) |
                   (static_cast<uint64_t>(block[i * 8 + 6]) << 8) |
                   static_cast<uint64_t>(block[i * 8 + 7]);
    }
    for (unsigned int i = 16; i < 80; ++i) {
        const uint64_t s0 = rotr64(words[i - 15], 1) ^ rotr64(words[i - 15], 8) ^
                            (words[i - 15] >> 7);
        const uint64_t s1 = rotr64(words[i - 2], 19) ^ rotr64(words[i - 2], 61) ^
                            (words[i - 2] >> 6);
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }

    uint64_t a = state_[0];
    uint64_t b = state_[1];
    uint64_t c = state_[2];
    uint64_t d = state_[3];
    uint64_t e = state_[4];
    uint64_t f = state_[5];
    uint64_t g = state_[6];
    uint64_t h = state_[7];

    for (unsigned int i = 0; i < 80; ++i) {
        const uint64_t s1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
        const uint64_t ch = (e & f) ^ ((~e) & g);
        const uint64_t temp1 = h + s1 + ch + kRoundConstants[i] + words[i];
        const uint64_t s0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
        const uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint64_t temp2 = s0 + maj;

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

Digest48 Sha384::finalize() {
    Digest48 digest{};
    if (finalized_) {
        return digest;
    }
    finalized_ = true;

    const uint64_t bit_length = total_length_ * 8ULL;

    uint8_t padding[128];
    std::memset(padding, 0, sizeof(padding));
    padding[0] = 0x80;

    const std::size_t remaining = 128 - buffer_length_;
    if (remaining >= 17) {
        std::memcpy(buffer_ + buffer_length_, padding, remaining - 16);
        store_be64(buffer_ + 112, 0);
        store_be64(buffer_ + 120, bit_length);
        compress_block(buffer_);
    } else {
        std::memcpy(buffer_ + buffer_length_, padding, remaining);
        compress_block(buffer_);
        std::memset(buffer_, 0, 112);
        store_be64(buffer_ + 112, 0);
        store_be64(buffer_ + 120, bit_length);
        compress_block(buffer_);
    }

    for (unsigned int i = 0; i < 6; ++i) {
        store_be64(digest.data() + i * 8, state_[i]);
    }
    return digest;
}

Digest48 Sha384::hash(ByteSpan data) {
    Sha384 hasher;
    hasher.update(data);
    return hasher.finalize();
}

Digest48 sha384_hash(ByteSpan data) {
    return Sha384::hash(data);
}

Digest48 sha384_hash(const uint8_t* data, std::size_t length) {
    Sha384 hasher;
    hasher.update(data, length);
    return hasher.finalize();
}

bool constant_time_equal(const Digest48& left, const Digest48& right) noexcept {
    uint8_t difference = 0;
    for (std::size_t i = 0; i < kSha384DigestSize; ++i) {
        difference |= static_cast<uint8_t>(left[i] ^ right[i]);
    }
    return difference == 0;
}

std::string to_hex(const Digest48& digest) {
    static const char kHex[] = "0123456789abcdef";
    std::string result;
    result.resize(digest.size() * 2);
    for (std::size_t i = 0; i < digest.size(); ++i) {
        result[i * 2] = kHex[digest[i] >> 4];
        result[i * 2 + 1] = kHex[digest[i] & 0x0f];
    }
    return result;
}

}  // namespace rot_verify
