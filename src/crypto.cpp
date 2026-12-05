#include "crypto.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>

namespace cmp {
namespace {

std::uint32_t rotateLeft(std::uint32_t value, std::uint32_t count) {
    return (value << count) | (value >> (32U - count));
}

std::uint32_t rotateRight32(std::uint32_t value, std::uint32_t count) {
    return (value >> count) | (value << (32U - count));
}

std::uint64_t rotateRight64(std::uint64_t value, std::uint64_t count) {
    return (value >> count) | (value << (64U - count));
}

void appendBigEndian32(ByteBuffer& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24U));
    out.push_back(static_cast<std::uint8_t>(value >> 16U));
    out.push_back(static_cast<std::uint8_t>(value >> 8U));
    out.push_back(static_cast<std::uint8_t>(value));
}

void appendBigEndian64(ByteBuffer& out, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        out.push_back(static_cast<std::uint8_t>(value >> static_cast<unsigned>(shift)));
    }
}

ByteBuffer sha1(const ByteBuffer& input) {
    std::uint32_t h0 = 0x67452301U;
    std::uint32_t h1 = 0xEFCDAB89U;
    std::uint32_t h2 = 0x98BADCFEU;
    std::uint32_t h3 = 0x10325476U;
    std::uint32_t h4 = 0xC3D2E1F0U;

    ByteBuffer message = input;
    std::uint64_t bitLength = static_cast<std::uint64_t>(message.size()) * 8U;
    message.push_back(0x80U);
    while ((message.size() % 64U) != 56U) {
        message.push_back(0x00U);
    }
    appendBigEndian64(message, bitLength);

    for (std::size_t offset = 0; offset < message.size(); offset += 64U) {
        std::uint32_t words[80] = {};
        for (std::size_t i = 0; i < 16U; ++i) {
            std::size_t p = offset + i * 4U;
            words[i] = (static_cast<std::uint32_t>(message[p]) << 24U) |
                       (static_cast<std::uint32_t>(message[p + 1]) << 16U) |
                       (static_cast<std::uint32_t>(message[p + 2]) << 8U) |
                       static_cast<std::uint32_t>(message[p + 3]);
        }
        for (std::size_t i = 16U; i < 80U; ++i) {
            words[i] = rotateLeft(words[i - 3U] ^ words[i - 8U] ^ words[i - 14U] ^ words[i - 16U], 1U);
        }

        std::uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
        for (std::size_t i = 0; i < 80U; ++i) {
            std::uint32_t f = 0, k = 0;
            if (i < 20U) {
                f = (b & c) | ((~b) & d);
                k = 0x5A827999U;
            } else if (i < 40U) {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1U;
            } else if (i < 60U) {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDCU;
            } else {
                f = b ^ c ^ d;
                k = 0xCA62C1D6U;
            }
            std::uint32_t temp = rotateLeft(a, 5U) + f + e + k + words[i];
            e = d;
            d = c;
            c = rotateLeft(b, 30U);
            b = a;
            a = temp;
        }
        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
        h4 += e;
    }

    ByteBuffer out;
    appendBigEndian32(out, h0);
    appendBigEndian32(out, h1);
    appendBigEndian32(out, h2);
    appendBigEndian32(out, h3);
    appendBigEndian32(out, h4);
    return out;
}

ByteBuffer sha256Family(const ByteBuffer& input, bool sha224) {
    static constexpr std::uint32_t k[64] = {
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
        0x90BEFFFAU, 0xA4506CEBU, 0xBEF9A3F7U, 0xC67178F2U,
    };

    std::uint32_t h0 = sha224 ? 0xC1059ED8U : 0x6A09E667U;
    std::uint32_t h1 = sha224 ? 0x367CD507U : 0xBB67AE85U;
    std::uint32_t h2 = sha224 ? 0x3070DD17U : 0x3C6EF372U;
    std::uint32_t h3 = sha224 ? 0xF70E5939U : 0xA54FF53AU;
    std::uint32_t h4 = sha224 ? 0xFFC00B31U : 0x510E527FU;
    std::uint32_t h5 = sha224 ? 0x68581511U : 0x9B05688CU;
    std::uint32_t h6 = sha224 ? 0x64F98FA7U : 0x1F83D9ABU;
    std::uint32_t h7 = sha224 ? 0xBEFA4FA4U : 0x5BE0CD19U;

    ByteBuffer message = input;
    std::uint64_t bitLength = static_cast<std::uint64_t>(message.size()) * 8U;
    message.push_back(0x80U);
    while ((message.size() % 64U) != 56U) {
        message.push_back(0x00U);
    }
    appendBigEndian64(message, bitLength);

    for (std::size_t offset = 0; offset < message.size(); offset += 64U) {
        std::uint32_t words[64] = {};
        for (std::size_t i = 0; i < 16U; ++i) {
            std::size_t p = offset + i * 4U;
            words[i] = (static_cast<std::uint32_t>(message[p]) << 24U) |
                       (static_cast<std::uint32_t>(message[p + 1]) << 16U) |
                       (static_cast<std::uint32_t>(message[p + 2]) << 8U) |
                       static_cast<std::uint32_t>(message[p + 3]);
        }
        for (std::size_t i = 16U; i < 64U; ++i) {
            std::uint32_t s0 = rotateRight32(words[i - 15U], 7U) ^
                               rotateRight32(words[i - 15U], 18U) ^
                               (words[i - 15U] >> 3U);
            std::uint32_t s1 = rotateRight32(words[i - 2U], 17U) ^
                               rotateRight32(words[i - 2U], 19U) ^
                               (words[i - 2U] >> 10U);
            words[i] = words[i - 16U] + s0 + words[i - 7U] + s1;
        }

        std::uint32_t a = h0, b = h1, c = h2, d = h3;
        std::uint32_t e = h4, f = h5, g = h6, h = h7;
        for (std::size_t i = 0; i < 64U; ++i) {
            std::uint32_t s1 = rotateRight32(e, 6U) ^ rotateRight32(e, 11U) ^ rotateRight32(e, 25U);
            std::uint32_t ch = (e & f) ^ ((~e) & g);
            std::uint32_t temp1 = h + s1 + ch + k[i] + words[i];
            std::uint32_t s0 = rotateRight32(a, 2U) ^ rotateRight32(a, 13U) ^ rotateRight32(a, 22U);
            std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            std::uint32_t temp2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
        h4 += e;
        h5 += f;
        h6 += g;
        h7 += h;
    }

    ByteBuffer out;
    appendBigEndian32(out, h0);
    appendBigEndian32(out, h1);
    appendBigEndian32(out, h2);
    appendBigEndian32(out, h3);
    if (!sha224) {
        appendBigEndian32(out, h4);
        appendBigEndian32(out, h5);
        appendBigEndian32(out, h6);
        appendBigEndian32(out, h7);
    }
    return out;
}

ByteBuffer sha512Family(const ByteBuffer& input, bool sha384) {
    static constexpr std::uint64_t k[80] = {
        0x428A2F98D728AE22ULL, 0x7137449123EF65CDULL, 0xB5C0FBCFEC4D3B2FULL, 0xE9B5DBA58189DBBCULL,
        0x3956C25BF348B538ULL, 0x59F111F1B605D019ULL, 0x923F82A4AF194F9BULL, 0xAB1C5ED5DA6D8118ULL,
        0xD807AA98A3030242ULL, 0x12835B0145706FBEULL, 0x243185BE4EE4B28CULL, 0x550C7DC3D5FFB4E2ULL,
        0x72BE5D74F27B896FULL, 0x80DEB1FE3B1696B1ULL, 0x9BDC06A725C71235ULL, 0xC19BF174CF692694ULL,
        0xE49B69C19EF14AD2ULL, 0xEFBE4786384F25E3ULL, 0x0FC19DC68B8CD5B5ULL, 0x240CA1CC77AC9C65ULL,
        0x2DE92C6F592B0275ULL, 0x4A7484AA6EA6E483ULL, 0x5CB0A9DCBD41FBD4ULL, 0x76F988DA831153B5ULL,
        0x983E5152EE66DFABULL, 0xA831C66D2DB43210ULL, 0xB00327C898FB213FULL, 0xBF597FC7BEEF0EE4ULL,
        0xC6E00BF33DA88FC2ULL, 0xD5A79147930AA725ULL, 0x06CA6351E003826FULL, 0x142929670A0E6E70ULL,
        0x27B70A8546D22FFCULL, 0x2E1B21385C26C926ULL, 0x4D2C6DFC5AC42AEDULL, 0x53380D139D95B3DFULL,
        0x650A73548BAF63DEULL, 0x766A0ABB3C77B2A8ULL, 0x81C2C92E47EDAEE6ULL, 0x92722C851482353BULL,
        0xA2BFE8A14CF10364ULL, 0xA81A664BBC423001ULL, 0xC24B8B70D0F89791ULL, 0xC76C51A30654BE30ULL,
        0xD192E819D6EF5218ULL, 0xD69906245565A910ULL, 0xF40E35855771202AULL, 0x106AA07032BBD1B8ULL,
        0x19A4C116B8D2D0C8ULL, 0x1E376C085141AB53ULL, 0x2748774CDF8EEB99ULL, 0x34B0BCB5E19B48A8ULL,
        0x391C0CB3C5C95A63ULL, 0x4ED8AA4AE3418ACBULL, 0x5B9CCA4F7763E373ULL, 0x682E6FF3D6B2B8A3ULL,
        0x748F82EE5DEFB2FCULL, 0x78A5636F43172F60ULL, 0x84C87814A1F0AB72ULL, 0x8CC702081A6439ECULL,
        0x90BEFFFA23631E28ULL, 0xA4506CEBDE82BDE9ULL, 0xBEF9A3F7B2C67915ULL, 0xC67178F2E372532BULL,
        0xCA273ECEEA26619CULL, 0xD186B8C721C0C207ULL, 0xEADA7DD6CDE0EB1EULL, 0xF57D4F7FEE6ED178ULL,
        0x06F067AA72176FBAULL, 0x0A637DC5A2C898A6ULL, 0x113F9804BEF90DAEULL, 0x1B710B35131C471BULL,
        0x28DB77F523047D84ULL, 0x32CAAB7B40C72493ULL, 0x3C9EBE0A15C9BEBCULL, 0x431D67C49C100D4CULL,
        0x4CC5D4BECB3E42B6ULL, 0x597F299CFC657E2AULL, 0x5FCB6FAB3AD6FAECULL, 0x6C44198C4A475817ULL,
    };

    std::uint64_t h0 = sha384 ? 0xCBBB9D5DC1059ED8ULL : 0x6A09E667F3BCC908ULL;
    std::uint64_t h1 = sha384 ? 0x629A292A367CD507ULL : 0xBB67AE8584CAA73BULL;
    std::uint64_t h2 = sha384 ? 0x9159015A3070DD17ULL : 0x3C6EF372FE94F82BULL;
    std::uint64_t h3 = sha384 ? 0x152FECD8F70E5939ULL : 0xA54FF53A5F1D36F1ULL;
    std::uint64_t h4 = sha384 ? 0x67332667FFC00B31ULL : 0x510E527FADE682D1ULL;
    std::uint64_t h5 = sha384 ? 0x8EB44A8768581511ULL : 0x9B05688C2B3E6C1FULL;
    std::uint64_t h6 = sha384 ? 0xDB0C2E0D64F98FA7ULL : 0x1F83D9ABFB41BD6BULL;
    std::uint64_t h7 = sha384 ? 0x47B5481DBEFA4FA4ULL : 0x5BE0CD19137E2179ULL;

    ByteBuffer message = input;
    std::uint64_t bitLength = static_cast<std::uint64_t>(message.size()) * 8U;
    message.push_back(0x80U);
    while ((message.size() % 128U) != 112U) {
        message.push_back(0x00U);
    }
    appendBigEndian64(message, 0U);
    appendBigEndian64(message, bitLength);

    for (std::size_t offset = 0; offset < message.size(); offset += 128U) {
        std::uint64_t words[80] = {};
        for (std::size_t i = 0; i < 16U; ++i) {
            std::size_t p = offset + i * 8U;
            std::uint64_t word = 0;
            for (std::size_t j = 0; j < 8U; ++j) {
                word = (word << 8U) | message[p + j];
            }
            words[i] = word;
        }
        for (std::size_t i = 16U; i < 80U; ++i) {
            std::uint64_t s0 = rotateRight64(words[i - 15U], 1U) ^
                                rotateRight64(words[i - 15U], 8U) ^
                                (words[i - 15U] >> 7U);
            std::uint64_t s1 = rotateRight64(words[i - 2U], 19U) ^
                                rotateRight64(words[i - 2U], 61U) ^
                                (words[i - 2U] >> 6U);
            words[i] = words[i - 16U] + s0 + words[i - 7U] + s1;
        }

        std::uint64_t a = h0, b = h1, c = h2, d = h3;
        std::uint64_t e = h4, f = h5, g = h6, h = h7;
        for (std::size_t i = 0; i < 80U; ++i) {
            std::uint64_t s1 = rotateRight64(e, 14U) ^ rotateRight64(e, 18U) ^ rotateRight64(e, 41U);
            std::uint64_t ch = (e & f) ^ ((~e) & g);
            std::uint64_t temp1 = h + s1 + ch + k[i] + words[i];
            std::uint64_t s0 = rotateRight64(a, 28U) ^ rotateRight64(a, 34U) ^ rotateRight64(a, 39U);
            std::uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
            std::uint64_t temp2 = s0 + maj;
            h = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        h0 += a;
        h1 += b;
        h2 += c;
        h3 += d;
        h4 += e;
        h5 += f;
        h6 += g;
        h7 += h;
    }

    ByteBuffer out;
    const std::uint64_t words[8] = {h0, h1, h2, h3, h4, h5, h6, h7};
    std::size_t count = sha384 ? 6U : 8U;
    for (std::size_t i = 0; i < count; ++i) {
        appendBigEndian64(out, words[i]);
    }
    return out;
}

} // namespace

std::optional<HashAlgorithm> hashAlgorithmFromOid(const std::string& oid) {
    static const struct Mapping {
        const char* oid;
        HashAlgorithm algorithm;
    } mappings[] = {
        {"1.2.840.113549.2.5", HashAlgorithm::Md5},
        {"1.3.14.3.2.26", HashAlgorithm::Sha1},
        {"2.16.840.1.101.3.4.2.4", HashAlgorithm::Sha224},
        {"2.16.840.1.101.3.4.2.1", HashAlgorithm::Sha256},
        {"2.16.840.1.101.3.4.2.2", HashAlgorithm::Sha384},
        {"2.16.840.1.101.3.4.2.3", HashAlgorithm::Sha512},
        {"2.16.840.1.101.3.4.2.7", HashAlgorithm::Sha3_224},
        {"2.16.840.1.101.3.4.2.8", HashAlgorithm::Sha3_256},
        {"2.16.840.1.101.3.4.2.9", HashAlgorithm::Sha3_384},
        {"2.16.840.1.101.3.4.2.10", HashAlgorithm::Sha3_512},
        {"1.2.840.113549.2.7", HashAlgorithm::Sha1},
        {"1.2.840.113549.2.8", HashAlgorithm::Sha224},
        {"1.2.840.113549.2.9", HashAlgorithm::Sha256},
        {"1.2.840.113549.2.10", HashAlgorithm::Sha384},
        {"1.2.840.113549.2.11", HashAlgorithm::Sha512},
        {"1.2.840.10045.4.1", HashAlgorithm::Sha1},
        {"1.2.840.10045.4.3.1", HashAlgorithm::Sha224},
        {"1.2.840.10045.4.3.2", HashAlgorithm::Sha256},
        {"1.2.840.10045.4.3.3", HashAlgorithm::Sha384},
        {"1.2.840.10045.4.3.4", HashAlgorithm::Sha512},
        {"1.2.840.113549.1.1.2", HashAlgorithm::Md5},
        {"1.2.840.113549.1.1.4", HashAlgorithm::Md5},
        {"1.2.840.113549.1.1.5", HashAlgorithm::Sha1},
        {"1.2.840.113549.1.1.14", HashAlgorithm::Sha224},
        {"1.2.840.113549.1.1.11", HashAlgorithm::Sha256},
        {"1.2.840.113549.1.1.12", HashAlgorithm::Sha384},
        {"1.2.840.113549.1.1.13", HashAlgorithm::Sha512},
        {"1.2.840.10040.4.3", HashAlgorithm::Sha1},
    };
    for (const auto& mapping : mappings) {
        if (oid == mapping.oid) {
            return mapping.algorithm;
        }
    }
    return std::nullopt;
}

const char* hashAlgorithmOid(HashAlgorithm algorithm) noexcept {
    switch (algorithm) {
    case HashAlgorithm::Md5: return "1.2.840.113549.2.5";
    case HashAlgorithm::Sha1: return "1.3.14.3.2.26";
    case HashAlgorithm::Sha224: return "2.16.840.1.101.3.4.2.4";
    case HashAlgorithm::Sha256: return "2.16.840.1.101.3.4.2.1";
    case HashAlgorithm::Sha384: return "2.16.840.1.101.3.4.2.2";
    case HashAlgorithm::Sha512: return "2.16.840.1.101.3.4.2.3";
    case HashAlgorithm::Sha3_224: return "2.16.840.1.101.3.4.2.7";
    case HashAlgorithm::Sha3_256: return "2.16.840.1.101.3.4.2.8";
    case HashAlgorithm::Sha3_384: return "2.16.840.1.101.3.4.2.9";
    case HashAlgorithm::Sha3_512: return "2.16.840.1.101.3.4.2.10";
    case HashAlgorithm::Unknown: break;
    }
    return "";
}

const char* hashAlgorithmName(HashAlgorithm algorithm) noexcept {
    switch (algorithm) {
    case HashAlgorithm::Md5: return "MD5";
    case HashAlgorithm::Sha1: return "SHA-1";
    case HashAlgorithm::Sha224: return "SHA-224";
    case HashAlgorithm::Sha256: return "SHA-256";
    case HashAlgorithm::Sha384: return "SHA-384";
    case HashAlgorithm::Sha512: return "SHA-512";
    case HashAlgorithm::Sha3_224: return "SHA3-224";
    case HashAlgorithm::Sha3_256: return "SHA3-256";
    case HashAlgorithm::Sha3_384: return "SHA3-384";
    case HashAlgorithm::Sha3_512: return "SHA3-512";
    case HashAlgorithm::Unknown: break;
    }
    return "unknown";
}

std::size_t hashOutputSize(HashAlgorithm algorithm) noexcept {
    switch (algorithm) {
    case HashAlgorithm::Md5: return 16;
    case HashAlgorithm::Sha1: return 20;
    case HashAlgorithm::Sha224: return 28;
    case HashAlgorithm::Sha256: return 32;
    case HashAlgorithm::Sha384: return 48;
    case HashAlgorithm::Sha512: return 64;
    case HashAlgorithm::Sha3_224: return 28;
    case HashAlgorithm::Sha3_256: return 32;
    case HashAlgorithm::Sha3_384: return 48;
    case HashAlgorithm::Sha3_512: return 64;
    case HashAlgorithm::Unknown: break;
    }
    return 0;
}

ByteBuffer calculateDigest(HashAlgorithm algorithm, const ByteBuffer& input) {
    switch (algorithm) {
    case HashAlgorithm::Sha1: return sha1(input);
    case HashAlgorithm::Sha224: return sha256Family(input, true);
    case HashAlgorithm::Sha256: return sha256Family(input, false);
    case HashAlgorithm::Sha384: return sha512Family(input, true);
    case HashAlgorithm::Sha512: return sha512Family(input, false);
    default: return {};
    }
}

namespace detail {

int digestStrengthRank(HashAlgorithm algorithm) noexcept {
    switch (algorithm) {
    case HashAlgorithm::Md5: return 0;
    case HashAlgorithm::Sha1: return 1;
    case HashAlgorithm::Sha224: return 2;
    case HashAlgorithm::Sha256: return 3;
    case HashAlgorithm::Sha384: return 4;
    case HashAlgorithm::Sha512: return 5;
    case HashAlgorithm::Sha3_224: return 2;
    case HashAlgorithm::Sha3_256: return 3;
    case HashAlgorithm::Sha3_384: return 4;
    case HashAlgorithm::Sha3_512: return 5;
    case HashAlgorithm::Unknown: break;
    }
    return -1;
}

int protectionDigestRank(HashAlgorithm algorithm) noexcept {
    return digestStrengthRank(algorithm);
}

std::optional<HashAlgorithm> digestAlgorithmFromOid(const std::string& oid) noexcept {
    static const struct Mapping {
        const char* oid;
        HashAlgorithm algorithm;
    } mappings[] = {
        {"1.2.840.113549.2.5", HashAlgorithm::Md5},
        {"1.3.14.3.2.26", HashAlgorithm::Sha1},
        {"2.16.840.1.101.3.4.2.4", HashAlgorithm::Sha224},
        {"2.16.840.1.101.3.4.2.1", HashAlgorithm::Sha256},
        {"2.16.840.1.101.3.4.2.2", HashAlgorithm::Sha384},
        {"2.16.840.1.101.3.4.2.3", HashAlgorithm::Sha512},
        {"2.16.840.1.101.3.4.2.7", HashAlgorithm::Sha3_224},
        {"2.16.840.1.101.3.4.2.8", HashAlgorithm::Sha3_256},
        {"2.16.840.1.101.3.4.2.9", HashAlgorithm::Sha3_384},
        {"2.16.840.1.101.3.4.2.10", HashAlgorithm::Sha3_512},
    };
    for (const auto& mapping : mappings) {
        if (oid == mapping.oid) {
            return mapping.algorithm;
        }
    }
    return std::nullopt;
}

bool isHmacOid(const std::string& oid, HashAlgorithm& algorithm) noexcept {
    if (oid == "1.2.840.113549.2.7") { algorithm = HashAlgorithm::Sha1; return true; }
    if (oid == "1.2.840.113549.2.8") { algorithm = HashAlgorithm::Sha224; return true; }
    if (oid == "1.2.840.113549.2.9") { algorithm = HashAlgorithm::Sha256; return true; }
    if (oid == "1.2.840.113549.2.10") { algorithm = HashAlgorithm::Sha384; return true; }
    if (oid == "1.2.840.113549.2.11") { algorithm = HashAlgorithm::Sha512; return true; }
    return false;
}

bool isWeakSignatureOid(const std::string& oid) noexcept {
    static const char* weak[] = {
        "1.2.840.113549.1.1.2",  // md2WithRSAEncryption
        "1.2.840.113549.1.1.4",  // md5WithRSAEncryption
        "1.2.840.113549.1.1.5",  // sha1WithRSAEncryption
        "1.2.840.10045.4.1",     // ecdsa-with-SHA1
        "1.2.840.10040.4.3",     // dsa-with-sha1
        "1.3.14.3.2.27",         // dsaWithSHA1
        "1.3.14.3.2.29",         // sha1WithRSASignature alias
        "1.3.14.3.2.13",         // md5WithRSA
    };
    for (const char* candidate : weak) {
        if (oid == candidate) {
            return true;
        }
    }
    return false;
}

bool isKnownStrongSignatureOid(const std::string& oid) noexcept {
    static const char* strong[] = {
        "1.2.840.113549.1.1.14", // sha224WithRSAEncryption
        "1.2.840.113549.1.1.11", // sha256WithRSAEncryption
        "1.2.840.113549.1.1.12", // sha384WithRSAEncryption
        "1.2.840.113549.1.1.13", // sha512WithRSAEncryption
        "1.2.840.10045.4.3.1",   // ecdsa-with-SHA224
        "1.2.840.10045.4.3.2",   // ecdsa-with-SHA256
        "1.2.840.10045.4.3.3",   // ecdsa-with-SHA384
        "1.2.840.10045.4.3.4",   // ecdsa-with-SHA512
        "1.3.101.112",           // Ed25519
        "1.3.101.113",           // Ed448
        "1.2.840.113549.1.1.10", // RSASSA-PSS
    };
    for (const char* candidate : strong) {
        if (oid == candidate) {
            return true;
        }
    }
    return false;
}

} // namespace detail
} // namespace cmp
