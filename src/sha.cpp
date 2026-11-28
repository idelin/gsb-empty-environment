// SPDX-License-Identifier: MIT

#include "dmverity/sha.hpp"

#include <cstring>

#include "dmverity/dm_verity.hpp"

namespace dmverity {
namespace {

inline std::uint32_t rotr32(std::uint32_t value, unsigned shift) {
    return (value >> shift) | (value << (32U - shift));
}

inline std::uint64_t rotr64(std::uint64_t value, unsigned shift) {
    return (value >> shift) | (value << (64U - shift));
}

inline std::uint32_t load_be32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

inline std::uint64_t load_be64(const std::uint8_t* p) {
    return (static_cast<std::uint64_t>(p[0]) << 56) |
           (static_cast<std::uint64_t>(p[1]) << 48) |
           (static_cast<std::uint64_t>(p[2]) << 40) |
           (static_cast<std::uint64_t>(p[3]) << 32) |
           (static_cast<std::uint64_t>(p[4]) << 24) |
           (static_cast<std::uint64_t>(p[5]) << 16) |
           (static_cast<std::uint64_t>(p[6]) << 8) |
           static_cast<std::uint64_t>(p[7]);
}

inline void store_be32(std::uint8_t* p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>(value >> 24);
    p[1] = static_cast<std::uint8_t>(value >> 16);
    p[2] = static_cast<std::uint8_t>(value >> 8);
    p[3] = static_cast<std::uint8_t>(value);
}

inline void store_be64(std::uint8_t* p, std::uint64_t value) {
    p[0] = static_cast<std::uint8_t>(value >> 56);
    p[1] = static_cast<std::uint8_t>(value >> 48);
    p[2] = static_cast<std::uint8_t>(value >> 40);
    p[3] = static_cast<std::uint8_t>(value >> 32);
    p[4] = static_cast<std::uint8_t>(value >> 24);
    p[5] = static_cast<std::uint8_t>(value >> 16);
    p[6] = static_cast<std::uint8_t>(value >> 8);
    p[7] = static_cast<std::uint8_t>(value);
}

}  // namespace

// ---------------------------------------------------------------------------
// SHA-256 (FIPS 180-4)
// ---------------------------------------------------------------------------

Sha256::Sha256() {
    static const std::uint32_t kInitialState[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
    std::memcpy(state_, kInitialState, sizeof(kInitialState));
}

void Sha256::compress(const std::uint8_t block[kBlockSize]) {
    static const std::uint32_t kRoundConstants[64] = {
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

    std::uint32_t message_schedule[64];
    for (int index = 0; index < 16; ++index) {
        message_schedule[index] = load_be32(block + 4 * index);
    }
    for (int index = 16; index < 64; ++index) {
        const std::uint32_t small =
            rotr32(message_schedule[index - 15], 7) ^
            rotr32(message_schedule[index - 15], 18) ^
            (message_schedule[index - 15] >> 3);
        const std::uint32_t large =
            rotr32(message_schedule[index - 2], 17) ^
            rotr32(message_schedule[index - 2], 19) ^
            (message_schedule[index - 2] >> 10);
        message_schedule[index] =
            message_schedule[index - 16] + small +
            message_schedule[index - 7] + large;
    }

    std::uint32_t a = state_[0];
    std::uint32_t b = state_[1];
    std::uint32_t c = state_[2];
    std::uint32_t d = state_[3];
    std::uint32_t e = state_[4];
    std::uint32_t f = state_[5];
    std::uint32_t g = state_[6];
    std::uint32_t h = state_[7];

    for (int round = 0; round < 64; ++round) {
        const std::uint32_t sigma1 =
            rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        const std::uint32_t choice = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 =
            h + sigma1 + choice + kRoundConstants[round] +
            message_schedule[round];
        const std::uint32_t sigma0 =
            rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temp2 = sigma0 + majority;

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

void Sha256::update(const std::uint8_t* data, std::size_t length) {
    bit_length_ += static_cast<std::uint64_t>(length) * 8U;
    while (length > 0) {
        const std::size_t space = kBlockSize - buffer_length_;
        const std::size_t chunk = length < space ? length : space;
        std::memcpy(buffer_ + buffer_length_, data, chunk);
        buffer_length_ += chunk;
        data += chunk;
        length -= chunk;
        if (buffer_length_ == kBlockSize) {
            compress(buffer_);
            buffer_length_ = 0;
        }
    }
}

void Sha256::finish(std::uint8_t digest[kDigestSize]) {
    if (!finished_) {
        buffer_[buffer_length_] = 0x80U;
        for (std::size_t index = buffer_length_ + 1; index < kBlockSize;
             ++index) {
            buffer_[index] = 0U;
        }
        if (buffer_length_ + 1U > kBlockSize - 8U) {
            compress(buffer_);
            std::memset(buffer_, 0, kBlockSize);
        }
        store_be64(buffer_ + kBlockSize - 8, bit_length_);
        compress(buffer_);
        finished_ = true;
    }
    for (int index = 0; index < 8; ++index) {
        store_be32(digest + 4 * index, state_[index]);
    }
}

// static
void Sha256::hash(const std::uint8_t* data, std::size_t length,
                  std::uint8_t digest[kDigestSize]) {
    Sha256 hasher;
    hasher.update(data, length);
    hasher.finish(digest);
}

// ---------------------------------------------------------------------------
// SHA-512 (FIPS 180-4)
// ---------------------------------------------------------------------------

Sha512::Sha512() {
    static const std::uint64_t kInitialState[8] = {
        0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL,
        0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
        0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
        0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL};
    std::memcpy(state_, kInitialState, sizeof(kInitialState));
}

void Sha512::compress(const std::uint8_t block[kBlockSize]) {
    static const std::uint64_t kRoundConstants[80] = {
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
        0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL};

    std::uint64_t message_schedule[80];
    for (int index = 0; index < 16; ++index) {
        message_schedule[index] = load_be64(block + 8 * index);
    }
    for (int index = 16; index < 80; ++index) {
        const std::uint64_t small =
            rotr64(message_schedule[index - 15], 1) ^
            rotr64(message_schedule[index - 15], 8) ^
            (message_schedule[index - 15] >> 7);
        const std::uint64_t large =
            rotr64(message_schedule[index - 2], 19) ^
            rotr64(message_schedule[index - 2], 61) ^
            (message_schedule[index - 2] >> 6);
        message_schedule[index] =
            message_schedule[index - 16] + small +
            message_schedule[index - 7] + large;
    }

    std::uint64_t a = state_[0];
    std::uint64_t b = state_[1];
    std::uint64_t c = state_[2];
    std::uint64_t d = state_[3];
    std::uint64_t e = state_[4];
    std::uint64_t f = state_[5];
    std::uint64_t g = state_[6];
    std::uint64_t h = state_[7];

    for (int round = 0; round < 80; ++round) {
        const std::uint64_t sigma1 =
            rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
        const std::uint64_t choice = (e & f) ^ ((~e) & g);
        const std::uint64_t temp1 =
            h + sigma1 + choice + kRoundConstants[round] +
            message_schedule[round];
        const std::uint64_t sigma0 =
            rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
        const std::uint64_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint64_t temp2 = sigma0 + majority;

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

void Sha512::update(const std::uint8_t* data, std::size_t length) {
    const std::uint64_t added_bits = static_cast<std::uint64_t>(length) * 8ULL;
    bit_length_low_ += added_bits;
    if (bit_length_low_ < added_bits) {
        ++bit_length_high_;
    }

    while (length > 0) {
        const std::size_t space = kBlockSize - buffer_length_;
        const std::size_t chunk = length < space ? length : space;
        std::memcpy(buffer_ + buffer_length_, data, chunk);
        buffer_length_ += chunk;
        data += chunk;
        length -= chunk;
        if (buffer_length_ == kBlockSize) {
            compress(buffer_);
            buffer_length_ = 0;
        }
    }
}

void Sha512::finish(std::uint8_t digest[kDigestSize]) {
    if (!finished_) {
        buffer_[buffer_length_] = 0x80U;
        for (std::size_t index = buffer_length_ + 1; index < kBlockSize;
             ++index) {
            buffer_[index] = 0U;
        }
        if (buffer_length_ + 1U > kBlockSize - 16U) {
            compress(buffer_);
            std::memset(buffer_, 0, kBlockSize);
        }
        store_be64(buffer_ + kBlockSize - 16, bit_length_high_);
        store_be64(buffer_ + kBlockSize - 8, bit_length_low_);
        compress(buffer_);
        finished_ = true;
    }
    for (int index = 0; index < 8; ++index) {
        store_be64(digest + 8 * index, state_[index]);
    }
}

// static
void Sha512::hash(const std::uint8_t* data, std::size_t length,
                  std::uint8_t digest[kDigestSize]) {
    Sha512 hasher;
    hasher.update(data, length);
    hasher.finish(digest);
}

std::vector<std::uint8_t> compute_digest(
    HashAlgorithm algorithm, const std::uint8_t* salt, std::size_t salt_size,
    const std::uint8_t* data, std::size_t data_size) {
    const std::size_t digest_size = digest_size_for(algorithm);
    std::vector<std::uint8_t> digest(digest_size);

    if (algorithm == HashAlgorithm::Sha256) {
        Sha256 hasher;
        if (salt != nullptr && salt_size > 0) {
            hasher.update(salt, salt_size);
        }
        hasher.update(data, data_size);
        hasher.finish(digest.data());
    } else {
        Sha512 hasher;
        if (salt != nullptr && salt_size > 0) {
            hasher.update(salt, salt_size);
        }
        hasher.update(data, data_size);
        hasher.finish(digest.data());
    }
    return digest;
}

}  // namespace dmverity
