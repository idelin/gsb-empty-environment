#include "protvirt/sha512.hpp"

#include <cstring>

namespace protvirt {

namespace {

inline uint64_t rotr64(uint64_t value, unsigned shift) {
    return (value >> shift) | (value << (64 - shift));
}

constexpr uint64_t K512[80] = {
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

constexpr std::array<uint64_t, 8> INITIAL_STATE = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL,
    0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
    0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL};

}  // namespace

Sha512::Sha512() { reset(); }

void Sha512::reset() {
    state_ = INITIAL_STATE;
    bit_length_ = 0;
    buffer_length_ = 0;
    finalized_ = false;
}

void Sha512::compress(const uint8_t block[BLOCK_SIZE]) {
    uint64_t w[80];
    for (int i = 0; i < 16; ++i) {
        w[i] = be_load64(block + 8 * i);
    }
    for (int t = 16; t < 80; ++t) {
        uint64_t x = w[t - 15];
        uint64_t s0 = rotr64(x, 1) ^ rotr64(x, 8) ^ (x >> 7);
        uint64_t y = w[t - 2];
        uint64_t s1 = rotr64(y, 19) ^ rotr64(y, 61) ^ (y >> 6);
        w[t] = w[t - 16] + s0 + w[t - 7] + s1;
    }

    uint64_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
    uint64_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];

    for (int t = 0; t < 80; ++t) {
        uint64_t s1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
        uint64_t ch = (e & f) ^ (~e & g);
        uint64_t temp1 = h + s1 + ch + K512[t] + w[t];
        uint64_t s0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
        uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint64_t temp2 = s0 + maj;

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

void Sha512::update(const uint8_t* data, std::size_t length) {
    if (finalized_) return;
    bit_length_ += static_cast<uint64_t>(length) * 8ULL;

    std::size_t offset = 0;
    if (buffer_length_ > 0) {
        std::size_t needed = BLOCK_SIZE - buffer_length_;
        std::size_t take = length < needed ? length : needed;
        std::memcpy(buffer_.data() + buffer_length_, data, take);
        buffer_length_ += take;
        offset += take;
        if (buffer_length_ == BLOCK_SIZE) {
            compress(buffer_.data());
            buffer_length_ = 0;
        }
    }

    while (length - offset >= BLOCK_SIZE) {
        compress(data + offset);
        offset += BLOCK_SIZE;
    }

    if (offset < length) {
        std::memcpy(buffer_.data(), data + offset, length - offset);
        buffer_length_ = length - offset;
    }
}

void Sha512::finalize(uint8_t digest[DIGEST_SIZE]) {
    if (finalized_) return;
    finalized_ = true;

    buffer_[buffer_length_] = 0x80;
    ++buffer_length_;

    if (buffer_length_ > BLOCK_SIZE - 16) {
        while (buffer_length_ < BLOCK_SIZE) buffer_[buffer_length_++] = 0;
        compress(buffer_.data());
        buffer_length_ = 0;
    }
    while (buffer_length_ < BLOCK_SIZE - 16) {
        buffer_[buffer_length_++] = 0;
    }

    // 128-bit big-endian length: high 64 bits are zero for messages < 2^64 bits.
    be_store64(buffer_.data() + (BLOCK_SIZE - 16), 0);
    be_store64(buffer_.data() + (BLOCK_SIZE - 8), bit_length_);
    compress(buffer_.data());

    for (std::size_t i = 0; i < 8; ++i) {
        be_store64(digest + 8 * i, state_[i]);
    }
}

std::array<uint8_t, Sha512::DIGEST_SIZE> Sha512::finalize() {
    std::array<uint8_t, DIGEST_SIZE> digest{};
    finalize(digest.data());
    return digest;
}

std::array<uint8_t, Sha512::DIGEST_SIZE> Sha512::hash(
    const uint8_t* data, std::size_t length) {
    Sha512 hasher;
    hasher.update(data, length);
    return hasher.finalize();
}

std::array<uint8_t, Sha512::DIGEST_SIZE> Sha512::hash(ByteSpan data) {
    return hash(data.data(), data.size());
}

std::array<uint8_t, Sha512::DIGEST_SIZE> Sha512::hash(
    const std::vector<uint8_t>& data) {
    return hash(data.data(), data.size());
}

std::string Sha512::hex(const uint8_t* data, std::size_t length) {
    return to_hex(ByteSpan(data, length));
}

}  // namespace protvirt
