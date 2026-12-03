#include "isis/security/crypto.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace isis::security {
namespace {

constexpr std::uint32_t rotl32(std::uint32_t value, unsigned bits) noexcept
{
    return (value << bits) | (value >> (32U - bits));
}

constexpr std::uint32_t rotr32(std::uint32_t value, unsigned bits) noexcept
{
    return (value >> bits) | (value << (32U - bits));
}

constexpr std::uint64_t rotr64(std::uint64_t value, unsigned bits) noexcept
{
    return (value >> bits) | (value << (64U - bits));
}

std::uint32_t load_be32(const Byte* data) noexcept
{
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

std::uint64_t load_be64(const Byte* data) noexcept
{
    return (static_cast<std::uint64_t>(data[0]) << 56U) |
           (static_cast<std::uint64_t>(data[1]) << 48U) |
           (static_cast<std::uint64_t>(data[2]) << 40U) |
           (static_cast<std::uint64_t>(data[3]) << 32U) |
           (static_cast<std::uint64_t>(data[4]) << 24U) |
           (static_cast<std::uint64_t>(data[5]) << 16U) |
           (static_cast<std::uint64_t>(data[6]) << 8U) |
           static_cast<std::uint64_t>(data[7]);
}

void store_be32(Bytes& output, std::uint32_t value)
{
    output.push_back(static_cast<Byte>(value >> 24U));
    output.push_back(static_cast<Byte>(value >> 16U));
    output.push_back(static_cast<Byte>(value >> 8U));
    output.push_back(static_cast<Byte>(value));
}

void store_be64(Bytes& output, std::uint64_t value)
{
    output.push_back(static_cast<Byte>(value >> 56U));
    output.push_back(static_cast<Byte>(value >> 48U));
    output.push_back(static_cast<Byte>(value >> 40U));
    output.push_back(static_cast<Byte>(value >> 32U));
    output.push_back(static_cast<Byte>(value >> 24U));
    output.push_back(static_cast<Byte>(value >> 16U));
    output.push_back(static_cast<Byte>(value >> 8U));
    output.push_back(static_cast<Byte>(value));
}

Bytes pad_message(const Bytes& message, std::size_t block_size,
                  std::size_t length_bytes)
{
    Bytes padded = message;
    padded.push_back(0x80U);
    while ((padded.size() % block_size) != (block_size - length_bytes)) {
        padded.push_back(0);
    }

    const std::uint64_t byte_length = static_cast<std::uint64_t>(message.size());
    if (length_bytes == 8) {
        store_be64(padded, byte_length << 3U);
    } else {
        store_be64(padded, byte_length >> 61U);
        store_be64(padded, byte_length << 3U);
    }
    return padded;
}

void sha1_compress(std::array<std::uint32_t, 5>& state, const Byte* block) noexcept
{
    std::uint32_t words[80];
    for (std::size_t i = 0; i < 16; ++i) {
        words[i] = load_be32(block + i * 4);
    }
    for (std::size_t i = 16; i < 80; ++i) {
        words[i] = rotl32(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^
                              words[i - 16],
                          1);
    }

    std::uint32_t a = state[0];
    std::uint32_t b = state[1];
    std::uint32_t c = state[2];
    std::uint32_t d = state[3];
    std::uint32_t e = state[4];

    for (std::size_t i = 0; i < 80; ++i) {
        std::uint32_t f = 0;
        std::uint32_t k = 0;
        if (i < 20) {
            f = (b & c) | ((~b) & d);
            k = 0x5a827999U;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1U;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdcU;
        } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6U;
        }
        const std::uint32_t temp = rotl32(a, 5) + f + e + k + words[i];
        e = d;
        d = c;
        c = rotl32(b, 30);
        b = a;
        a = temp;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

Bytes sha1(const Bytes& message)
{
    std::array<std::uint32_t, 5> state = {
        0x67452301U,
        0xefcdab89U,
        0x98badcfeU,
        0x10325476U,
        0xc3d2e1f0U,
    };
    const Bytes padded = pad_message(message, 64, 8);
    for (std::size_t offset = 0; offset < padded.size(); offset += 64) {
        sha1_compress(state, padded.data() + offset);
    }

    Bytes output;
    output.reserve(20);
    for (std::uint32_t value : state) {
        store_be32(output, value);
    }
    return output;
}

constexpr std::uint32_t kSha256[64] = {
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
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

void sha256_compress(std::array<std::uint32_t, 8>& state,
                     const Byte* block) noexcept
{
    std::uint32_t words[64];
    for (std::size_t i = 0; i < 16; ++i) {
        words[i] = load_be32(block + i * 4);
    }
    for (std::size_t i = 16; i < 64; ++i) {
        const std::uint32_t s0 =
            rotr32(words[i - 15], 7) ^ rotr32(words[i - 15], 18) ^
            (words[i - 15] >> 3U);
        const std::uint32_t s1 =
            rotr32(words[i - 2], 17) ^ rotr32(words[i - 2], 19) ^
            (words[i - 2] >> 10U);
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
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
        const std::uint32_t sum1 =
            rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        const std::uint32_t choose = (e & f) ^ ((~e) & g);
        const std::uint32_t temp1 =
            h + sum1 + choose + kSha256[i] + words[i];
        const std::uint32_t sum0 =
            rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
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

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

Bytes sha256_family(const Bytes& message, bool use_sha224)
{
    std::array<std::uint32_t, 8> state{};
    if (use_sha224) {
        state = {
            0xc1059ed8U, 0x367cd507U, 0x3070dd17U, 0xf70e5939U,
            0xffc00b31U, 0x68581511U, 0x64f98fa7U, 0xbefa4fa4U,
        };
    } else {
        state = {
            0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
            0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
        };
    }

    const Bytes padded = pad_message(message, 64, 8);
    for (std::size_t offset = 0; offset < padded.size(); offset += 64) {
        sha256_compress(state, padded.data() + offset);
    }

    const std::size_t words = use_sha224 ? 7 : 8;
    Bytes output;
    output.reserve(words * 4);
    for (std::size_t i = 0; i < words; ++i) {
        store_be32(output, state[i]);
    }
    return output;
}

constexpr std::uint64_t kSha512[80] = {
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

void sha512_compress(std::array<std::uint64_t, 8>& state,
                     const Byte* block) noexcept
{
    std::uint64_t words[80];
    for (std::size_t i = 0; i < 16; ++i) {
        words[i] = load_be64(block + i * 8);
    }
    for (std::size_t i = 16; i < 80; ++i) {
        const std::uint64_t s0 =
            rotr64(words[i - 15], 1) ^ rotr64(words[i - 15], 8) ^
            (words[i - 15] >> 7U);
        const std::uint64_t s1 =
            rotr64(words[i - 2], 19) ^ rotr64(words[i - 2], 61) ^
            (words[i - 2] >> 6U);
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }

    std::uint64_t a = state[0];
    std::uint64_t b = state[1];
    std::uint64_t c = state[2];
    std::uint64_t d = state[3];
    std::uint64_t e = state[4];
    std::uint64_t f = state[5];
    std::uint64_t g = state[6];
    std::uint64_t h = state[7];

    for (std::size_t i = 0; i < 80; ++i) {
        const std::uint64_t sum1 =
            rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
        const std::uint64_t choose = (e & f) ^ ((~e) & g);
        const std::uint64_t temp1 =
            h + sum1 + choose + kSha512[i] + words[i];
        const std::uint64_t sum0 =
            rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
        const std::uint64_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint64_t temp2 = sum0 + majority;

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

Bytes sha512_family(const Bytes& message, bool use_sha384)
{
    std::array<std::uint64_t, 8> state{};
    if (use_sha384) {
        state = {
            0xcbbb9d5dc1059ed8ULL, 0x629a292a367cd507ULL,
            0x9159015a3070dd17ULL, 0x152fecd8f70e5939ULL,
            0x67332667ffc00b31ULL, 0x8eb44a8768581511ULL,
            0xdb0c2e0d64f98fa7ULL, 0x47b5481dbefa4fa4ULL,
        };
    } else {
        state = {
            0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL,
            0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
            0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
            0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
        };
    }

    const Bytes padded = pad_message(message, 128, 16);
    for (std::size_t offset = 0; offset < padded.size(); offset += 128) {
        sha512_compress(state, padded.data() + offset);
    }

    const std::size_t words = use_sha384 ? 6 : 8;
    Bytes output;
    output.reserve(words * 8);
    for (std::size_t i = 0; i < words; ++i) {
        store_be64(output, state[i]);
    }
    return output;
}

Bytes hash_bytes(HashAlgorithm algorithm, const Bytes& message)
{
    switch (algorithm) {
    case HashAlgorithm::Sha1:
        return sha1(message);
    case HashAlgorithm::Sha224:
        return sha256_family(message, true);
    case HashAlgorithm::Sha256:
        return sha256_family(message, false);
    case HashAlgorithm::Sha384:
        return sha512_family(message, true);
    case HashAlgorithm::Sha512:
        return sha512_family(message, false);
    }
    return {};
}

} // namespace

std::size_t digest_bytes(HashAlgorithm algorithm) noexcept
{
    switch (algorithm) {
    case HashAlgorithm::Sha1:
        return 20;
    case HashAlgorithm::Sha224:
        return 28;
    case HashAlgorithm::Sha256:
        return 32;
    case HashAlgorithm::Sha384:
        return 48;
    case HashAlgorithm::Sha512:
        return 64;
    }
    return 0;
}

std::size_t hmac_block_bytes(HashAlgorithm algorithm) noexcept
{
    switch (algorithm) {
    case HashAlgorithm::Sha1:
    case HashAlgorithm::Sha224:
    case HashAlgorithm::Sha256:
        return 64;
    case HashAlgorithm::Sha384:
    case HashAlgorithm::Sha512:
        return 128;
    }
    return 0;
}

const char* to_string(HashAlgorithm algorithm) noexcept
{
    switch (algorithm) {
    case HashAlgorithm::Sha1:
        return "HMAC-SHA-1";
    case HashAlgorithm::Sha224:
        return "HMAC-SHA-224";
    case HashAlgorithm::Sha256:
        return "HMAC-SHA-256";
    case HashAlgorithm::Sha384:
        return "HMAC-SHA-384";
    case HashAlgorithm::Sha512:
        return "HMAC-SHA-512";
    }
    return "unknown";
}

Bytes digest(HashAlgorithm algorithm, const Bytes& message)
{
    return hash_bytes(algorithm, message);
}

Bytes hmac(HashAlgorithm algorithm, const Bytes& key, const Bytes& message)
{
    const std::size_t block_size = hmac_block_bytes(algorithm);
    if (block_size == 0) {
        return {};
    }

    Bytes normalized_key = key;
    if (normalized_key.size() > block_size) {
        normalized_key = hash_bytes(algorithm, normalized_key);
    }
    normalized_key.resize(block_size, 0);

    Bytes inner_pad(block_size, 0x36U);
    Bytes outer_pad(block_size, 0x5cU);
    for (std::size_t i = 0; i < block_size; ++i) {
        inner_pad[i] ^= normalized_key[i];
        outer_pad[i] ^= normalized_key[i];
    }

    Bytes inner;
    inner.reserve(block_size + message.size());
    inner.insert(inner.end(), inner_pad.begin(), inner_pad.end());
    inner.insert(inner.end(), message.begin(), message.end());
    const Bytes inner_hash = hash_bytes(algorithm, inner);

    Bytes outer;
    outer.reserve(block_size + inner_hash.size());
    outer.insert(outer.end(), outer_pad.begin(), outer_pad.end());
    outer.insert(outer.end(), inner_hash.begin(), inner_hash.end());
    return hash_bytes(algorithm, outer);
}

bool constant_time_equal(const Bytes& lhs, const Bytes& rhs) noexcept
{
    if (lhs.size() != rhs.size()) {
        return false;
    }

    Byte difference = 0;
    for (std::size_t i = 0; i < lhs.size(); ++i) {
        difference |= static_cast<Byte>(lhs[i] ^ rhs[i]);
    }
    return difference == 0;
}

} // namespace isis::security
