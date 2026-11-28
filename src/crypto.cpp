#include "pgp/crypto.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace pgp {
namespace {

constexpr std::uint32_t rotr32(std::uint32_t value, unsigned int count) noexcept {
    return (value >> count) | (value << (32U - count));
}

constexpr std::uint32_t rotl32(std::uint32_t value, unsigned int count) noexcept {
    return (value << count) | (value >> (32U - count));
}

constexpr std::uint32_t load_be32(const std::uint8_t* data) noexcept {
    return (static_cast<std::uint32_t>(data[0]) << 24U) |
           (static_cast<std::uint32_t>(data[1]) << 16U) |
           (static_cast<std::uint32_t>(data[2]) << 8U) |
           static_cast<std::uint32_t>(data[3]);
}

void store_be32(std::uint8_t* output, std::uint32_t value) noexcept {
    output[0] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
    output[1] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    output[2] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    output[3] = static_cast<std::uint8_t>(value & 0xFFU);
}

void store_be64(std::uint8_t* output, std::uint64_t value) noexcept {
    output[0] = static_cast<std::uint8_t>((value >> 56U) & 0xFFU);
    output[1] = static_cast<std::uint8_t>((value >> 48U) & 0xFFU);
    output[2] = static_cast<std::uint8_t>((value >> 40U) & 0xFFU);
    output[3] = static_cast<std::uint8_t>((value >> 32U) & 0xFFU);
    output[4] = static_cast<std::uint8_t>((value >> 24U) & 0xFFU);
    output[5] = static_cast<std::uint8_t>((value >> 16U) & 0xFFU);
    output[6] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
    output[7] = static_cast<std::uint8_t>(value & 0xFFU);
}

struct Sha1Context {
    std::array<std::uint32_t, 5> state{
        0x67452301U, 0xEFCDAB89U, 0x98BADCFEU, 0x10325476U, 0xC3D2E1F0U};
    std::array<std::uint8_t, 64> buffer{};
    std::uint64_t total_bytes = 0;
    std::size_t buffered = 0;
};

void sha1_compress(Sha1Context& context, const std::uint8_t* block) noexcept {
    std::array<std::uint32_t, 80> words{};
    for (std::size_t i = 0; i < 16; ++i) {
        words[i] = load_be32(block + (i * 4U));
    }
    for (std::size_t i = 16; i < words.size(); ++i) {
        words[i] = rotl32(words[i - 3] ^ words[i - 8] ^ words[i - 14] ^ words[i - 16], 1U);
    }

    std::uint32_t a = context.state[0];
    std::uint32_t b = context.state[1];
    std::uint32_t c = context.state[2];
    std::uint32_t d = context.state[3];
    std::uint32_t e = context.state[4];

    for (std::size_t i = 0; i < words.size(); ++i) {
        std::uint32_t function = 0;
        std::uint32_t constant = 0;
        if (i < 20U) {
            function = (b & c) | ((~b) & d);
            constant = 0x5A827999U;
        } else if (i < 40U) {
            function = b ^ c ^ d;
            constant = 0x6ED9EBA1U;
        } else if (i < 60U) {
            function = (b & c) | (b & d) | (c & d);
            constant = 0x8F1BBCDCU;
        } else {
            function = b ^ c ^ d;
            constant = 0xCA62C1D6U;
        }
        const std::uint32_t temporary =
            rotl32(a, 5U) + function + e + constant + words[i];
        e = d;
        d = c;
        c = rotl32(b, 30U);
        b = a;
        a = temporary;
    }

    context.state[0] += a;
    context.state[1] += b;
    context.state[2] += c;
    context.state[3] += d;
    context.state[4] += e;
}

void sha1_update(Sha1Context& context, const std::uint8_t* data,
                 std::size_t size) noexcept {
    context.total_bytes += static_cast<std::uint64_t>(size);
    std::size_t offset = 0;
    while (offset < size) {
        const std::size_t available = context.buffer.size() - context.buffered;
        const std::size_t remaining = size - offset;
        const std::size_t take = remaining < available ? remaining : available;
        for (std::size_t i = 0; i < take; ++i) {
            context.buffer[context.buffered + i] = data[offset + i];
        }
        context.buffered += take;
        offset += take;
        if (context.buffered == context.buffer.size()) {
            sha1_compress(context, context.buffer.data());
            context.buffered = 0;
        }
    }
}

Sha1Digest sha1_finish(Sha1Context& context) noexcept {
    const std::uint64_t bit_length = context.total_bytes * 8U;
    context.buffer[context.buffered] = 0x80U;
    ++context.buffered;

    if (context.buffered > 56U) {
        while (context.buffered < 64U) {
            context.buffer[context.buffered] = 0;
            ++context.buffered;
        }
        sha1_compress(context, context.buffer.data());
        context.buffered = 0;
    }
    while (context.buffered < 56U) {
        context.buffer[context.buffered] = 0;
        ++context.buffered;
    }
    store_be64(context.buffer.data() + 56U, bit_length);
    sha1_compress(context, context.buffer.data());

    Sha1Digest digest;
    for (std::size_t i = 0; i < digest.bytes.size() / 4U; ++i) {
        store_be32(digest.bytes.data() + (i * 4U), context.state[i]);
    }
    return digest;
}

struct Sha256Context {
    std::array<std::uint32_t, 8> state{
        0x6A09E667U, 0xBB67AE85U, 0x3C6EF372U, 0xA54FF53AU,
        0x510E527FU, 0x9B05688CU, 0x1F83D9ABU, 0x5BE0CD19U};
    std::array<std::uint8_t, 64> buffer{};
    std::uint64_t total_bytes = 0;
    std::size_t buffered = 0;
};

constexpr std::array<std::uint32_t, 64> kSha256Constants{
    0x428A2F98U, 0x71374491U, 0xB5C0FBCFU, 0xE9B5DBA5U,
    0x3956C25BU, 0x59F111F1U, 0x923F82A4U, 0xAB1C5ED5U,
    0xD807AA98U, 0x12835B01U, 0x243185BEU, 0x550C7DC3U,
    0x72BE5D74U, 0x80DEB1FEU, 0x9BDC06A7U, 0xC19BF174U,
    0xE49B69C1U, 0xEFBE4786U, 0x0FC19DC6U, 0x240CA1CCU,
    0x2DE92C6FU, 0x4A7484AAU, 0x5CB0A9DCU, 0x76F988DAU,
    0x983E5152U, 0xA831C66DU, 0xB00327C8U, 0xBF597FC7U,
    0xC6E00BF3U, 0xD5A79147U, 0x06CA6351U, 0x14292967U,
    0x27B70A85U, 0x2E1B2138U, 0x4D2C6DFCU, 0x53380D13U,
    0x650A7354U, 0x766A0ABBU, 0x81C2C92EU, 0x92722C85U,
    0xA2BFE8A1U, 0xA81A664BU, 0xC24B8B70U, 0xC76C51A3U,
    0xD192E819U, 0xD6990624U, 0xF40E3585U, 0x106AA070U,
    0x19A4C116U, 0x1E376C08U, 0x2748774CU, 0x34B0BCB5U,
    0x391C0CB3U, 0x4ED8AA4AU, 0x5B9CCA4FU, 0x682E6FF3U,
    0x748F82EEU, 0x78A5636FU, 0x84C87814U, 0x8CC70208U,
    0x90BEFFFAU, 0xA4506CEBU, 0xBEF9A3F7U, 0xC67178F2U};

void sha256_compress(Sha256Context& context, const std::uint8_t* block) noexcept {
    std::array<std::uint32_t, 64> words{};
    for (std::size_t i = 0; i < 16U; ++i) {
        words[i] = load_be32(block + (i * 4U));
    }
    for (std::size_t i = 16U; i < words.size(); ++i) {
        const std::uint32_t sigma0 =
            rotr32(words[i - 15U], 7U) ^ rotr32(words[i - 15U], 18U) ^
            (words[i - 15U] >> 3U);
        const std::uint32_t sigma1 =
            rotr32(words[i - 2U], 17U) ^ rotr32(words[i - 2U], 19U) ^
            (words[i - 2U] >> 10U);
        words[i] = words[i - 16U] + sigma0 + words[i - 7U] + sigma1;
    }

    std::uint32_t a = context.state[0];
    std::uint32_t b = context.state[1];
    std::uint32_t c = context.state[2];
    std::uint32_t d = context.state[3];
    std::uint32_t e = context.state[4];
    std::uint32_t f = context.state[5];
    std::uint32_t g = context.state[6];
    std::uint32_t h = context.state[7];

    for (std::size_t i = 0; i < words.size(); ++i) {
        const std::uint32_t sum1 =
            rotr32(e, 6U) ^ rotr32(e, 11U) ^ rotr32(e, 25U);
        const std::uint32_t choice = (e & f) ^ ((~e) & g);
        const std::uint32_t temporary1 =
            h + sum1 + choice + kSha256Constants[i] + words[i];
        const std::uint32_t sum0 =
            rotr32(a, 2U) ^ rotr32(a, 13U) ^ rotr32(a, 22U);
        const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const std::uint32_t temporary2 = sum0 + majority;

        h = g;
        g = f;
        f = e;
        e = d + temporary1;
        d = c;
        c = b;
        b = a;
        a = temporary1 + temporary2;
    }

    context.state[0] += a;
    context.state[1] += b;
    context.state[2] += c;
    context.state[3] += d;
    context.state[4] += e;
    context.state[5] += f;
    context.state[6] += g;
    context.state[7] += h;
}

void sha256_update(Sha256Context& context, const std::uint8_t* data,
                   std::size_t size) noexcept {
    context.total_bytes += static_cast<std::uint64_t>(size);
    std::size_t offset = 0;
    while (offset < size) {
        const std::size_t available = context.buffer.size() - context.buffered;
        const std::size_t remaining = size - offset;
        const std::size_t take = remaining < available ? remaining : available;
        for (std::size_t i = 0; i < take; ++i) {
            context.buffer[context.buffered + i] = data[offset + i];
        }
        context.buffered += take;
        offset += take;
        if (context.buffered == context.buffer.size()) {
            sha256_compress(context, context.buffer.data());
            context.buffered = 0;
        }
    }
}

Sha256Digest sha256_finish(Sha256Context& context) noexcept {
    const std::uint64_t bit_length = context.total_bytes * 8U;
    context.buffer[context.buffered] = 0x80U;
    ++context.buffered;

    if (context.buffered > 56U) {
        while (context.buffered < 64U) {
            context.buffer[context.buffered] = 0;
            ++context.buffered;
        }
        sha256_compress(context, context.buffer.data());
        context.buffered = 0;
    }
    while (context.buffered < 56U) {
        context.buffer[context.buffered] = 0;
        ++context.buffered;
    }
    store_be64(context.buffer.data() + 56U, bit_length);
    sha256_compress(context, context.buffer.data());

    Sha256Digest digest;
    for (std::size_t i = 0; i < digest.bytes.size() / 4U; ++i) {
        store_be32(digest.bytes.data() + (i * 4U), context.state[i]);
    }
    return digest;
}

std::string hex_bytes(const std::uint8_t* data, std::size_t size) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(size * 2U);
    for (std::size_t i = 0; i < size; ++i) {
        const std::uint8_t value = data[i];
        result.push_back(digits[static_cast<std::size_t>(value >> 4U)]);
        result.push_back(digits[static_cast<std::size_t>(value & 0x0FU)]);
    }
    return result;
}

}  // namespace

Sha1Digest sha1(ByteView input) noexcept {
    Sha1Context context;
    sha1_update(context, input.data, input.size);
    return sha1_finish(context);
}

Sha256Digest sha256(ByteView input) noexcept {
    Sha256Context context;
    sha256_update(context, input.data, input.size);
    return sha256_finish(context);
}

std::string to_hex(ByteView bytes) {
    return hex_bytes(bytes.data, bytes.size);
}

std::string to_hex(const Sha1Digest& digest) {
    return hex_bytes(digest.bytes.data(), digest.bytes.size());
}

std::string to_hex(const Sha256Digest& digest) {
    return hex_bytes(digest.bytes.data(), digest.bytes.size());
}

}  // namespace pgp
