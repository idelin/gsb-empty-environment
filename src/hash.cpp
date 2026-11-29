#include "internal.hpp"

#include <array>
#include <limits>

namespace msixaudit {
namespace detail {

namespace {

constexpr std::array<std::uint32_t, 64> kSha256Constants = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U,
    0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
    0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U, 0xe49b69c1U, 0xefbe4786U,
    0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
    0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
    0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U, 0xa2bfe8a1U, 0xa81a664bU,
    0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU,
    0x5b9cca4fU, 0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

constexpr std::array<std::uint64_t, 80> kSha512Constants = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL,
    0xe9b5dba58189dbbcULL, 0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL,
    0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL, 0xd807aa98a3030242ULL,
    0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL,
    0xc19bf174cf692694ULL, 0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL,
    0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL, 0x2de92c6f592b0275ULL,
    0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL,
    0xbf597fc7beef0ee4ULL, 0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL,
    0x06ca6351e003826fULL, 0x142929670a0e6e70ULL, 0x27b70a8546d22ffcULL,
    0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL,
    0x92722c851482353bULL, 0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL,
    0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL, 0xd192e819d6ef5218ULL,
    0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL,
    0x34b0bcb5e19b48a8ULL, 0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL,
    0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL, 0x748f82ee5defb2fcULL,
    0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL,
    0xc67178f2e372532bULL, 0xca273eceea26619cULL, 0xd186b8c721c0c207ULL,
    0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL, 0x06f067aa72176fbaULL,
    0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL,
    0x431d67c49c100d4cULL, 0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL,
    0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL,
};

constexpr std::uint32_t rotate_right_32(std::uint32_t value, unsigned count) {
    return static_cast<std::uint32_t>((value >> count) | (value << (32U - count)));
}

constexpr std::uint64_t rotate_right_64(std::uint64_t value, unsigned count) {
    return (value >> count) | (value << (64U - count));
}

std::vector<std::uint8_t> pad_message(ByteView data, std::size_t block_size,
                                      std::size_t length_offset) {
    std::vector<std::uint8_t> message(data.begin(), data.end());
    const std::uint64_t bit_length =
        static_cast<std::uint64_t>(data.size) * static_cast<std::uint64_t>(8U);
    message.push_back(0x80U);
    while ((message.size() % block_size) != length_offset) {
        message.push_back(0U);
    }
    if (block_size == 64U) {
        for (unsigned index = 0; index < 8U; ++index) {
            const unsigned shift = static_cast<unsigned>(56U - index * 8U);
            message.push_back(static_cast<std::uint8_t>((bit_length >> shift) & 0xFFU));
        }
    } else {
        for (unsigned index = 0; index < 8U; ++index) {
            message.push_back(0U);
        }
        for (unsigned index = 0; index < 8U; ++index) {
            const unsigned shift = static_cast<unsigned>(56U - index * 8U);
            message.push_back(static_cast<std::uint8_t>((bit_length >> shift) & 0xFFU));
        }
    }
    return message;
}

void append_digest(std::vector<std::uint8_t>& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void append_digest(std::vector<std::uint8_t>& output, std::uint64_t value) {
    for (unsigned index = 0; index < 8U; ++index) {
        const unsigned shift = static_cast<unsigned>(56U - index * 8U);
        output.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
    }
}

std::vector<std::uint8_t> sha256_impl(ByteView data) {
    std::vector<std::uint8_t> message = pad_message(data, 64U, 56U);
    std::array<std::uint32_t, 8> state = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
    };

    for (std::size_t block = 0; block < message.size(); block += 64U) {
        std::array<std::uint32_t, 64> words{};
        for (std::size_t index = 0; index < 16U; ++index) {
            const std::size_t offset = block + index * 4U;
            words[index] =
                (static_cast<std::uint32_t>(message[offset]) << 24U) |
                (static_cast<std::uint32_t>(message[offset + 1U]) << 16U) |
                (static_cast<std::uint32_t>(message[offset + 2U]) << 8U) |
                static_cast<std::uint32_t>(message[offset + 3U]);
        }
        for (std::size_t index = 16U; index < 64U; ++index) {
            const std::uint32_t s0 =
                rotate_right_32(words[index - 15U], 7U) ^
                rotate_right_32(words[index - 15U], 18U) ^
                (words[index - 15U] >> 3U);
            const std::uint32_t s1 =
                rotate_right_32(words[index - 2U], 17U) ^
                rotate_right_32(words[index - 2U], 19U) ^
                (words[index - 2U] >> 10U);
            words[index] = static_cast<std::uint32_t>(
                words[index - 16U] + s0 + words[index - 7U] + s1);
        }

        std::uint32_t a = state[0];
        std::uint32_t b = state[1];
        std::uint32_t c = state[2];
        std::uint32_t d = state[3];
        std::uint32_t e = state[4];
        std::uint32_t f = state[5];
        std::uint32_t g = state[6];
        std::uint32_t h = state[7];

        for (std::size_t index = 0; index < 64U; ++index) {
            const std::uint32_t sum1 =
                rotate_right_32(e, 6U) ^ rotate_right_32(e, 11U) ^
                rotate_right_32(e, 25U);
            const std::uint32_t choose = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = static_cast<std::uint32_t>(
                h + sum1 + choose + kSha256Constants[index] + words[index]);
            const std::uint32_t sum0 =
                rotate_right_32(a, 2U) ^ rotate_right_32(a, 13U) ^
                rotate_right_32(a, 22U);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = static_cast<std::uint32_t>(sum0 + majority);

            h = g;
            g = f;
            f = e;
            e = static_cast<std::uint32_t>(d + temp1);
            d = c;
            c = b;
            b = a;
            a = static_cast<std::uint32_t>(temp1 + temp2);
        }

        state[0] = static_cast<std::uint32_t>(state[0] + a);
        state[1] = static_cast<std::uint32_t>(state[1] + b);
        state[2] = static_cast<std::uint32_t>(state[2] + c);
        state[3] = static_cast<std::uint32_t>(state[3] + d);
        state[4] = static_cast<std::uint32_t>(state[4] + e);
        state[5] = static_cast<std::uint32_t>(state[5] + f);
        state[6] = static_cast<std::uint32_t>(state[6] + g);
        state[7] = static_cast<std::uint32_t>(state[7] + h);
    }

    std::vector<std::uint8_t> digest;
    digest.reserve(32U);
    for (std::uint32_t word : state) {
        append_digest(digest, word);
    }
    return digest;
}

std::vector<std::uint8_t> sha512_impl(ByteView data, bool is_384) {
    std::vector<std::uint8_t> message = pad_message(data, 128U, 112U);
    std::array<std::uint64_t, 8> state = {
        0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL,
        0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
        0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL,
        0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL,
    };
    if (is_384) {
        state = {
            0xcbbb9d5dc1059ed8ULL, 0x629a292a367cd507ULL,
            0x9159015a3070dd17ULL, 0x152fecd8f70e5939ULL,
            0x67332667ffc00b31ULL, 0x8eb44a8768581511ULL,
            0xdb0c2e0d64f98fa7ULL, 0x47b5481dbefa4fa4ULL,
        };
    }

    for (std::size_t block = 0; block < message.size(); block += 128U) {
        std::array<std::uint64_t, 80> words{};
        for (std::size_t index = 0; index < 16U; ++index) {
            const std::size_t offset = block + index * 8U;
            std::uint64_t word = 0;
            for (unsigned byte = 0; byte < 8U; ++byte) {
                word = (word << 8U) | static_cast<std::uint64_t>(message[offset + byte]);
            }
            words[index] = word;
        }
        for (std::size_t index = 16U; index < 80U; ++index) {
            const std::uint64_t s0 =
                rotate_right_64(words[index - 15U], 1U) ^
                rotate_right_64(words[index - 15U], 8U) ^
                (words[index - 15U] >> 7U);
            const std::uint64_t s1 =
                rotate_right_64(words[index - 2U], 19U) ^
                rotate_right_64(words[index - 2U], 61U) ^
                (words[index - 2U] >> 6U);
            words[index] =
                words[index - 16U] + s0 + words[index - 7U] + s1;
        }

        std::uint64_t a = state[0];
        std::uint64_t b = state[1];
        std::uint64_t c = state[2];
        std::uint64_t d = state[3];
        std::uint64_t e = state[4];
        std::uint64_t f = state[5];
        std::uint64_t g = state[6];
        std::uint64_t h = state[7];

        for (std::size_t index = 0; index < 80U; ++index) {
            const std::uint64_t sum1 =
                rotate_right_64(e, 14U) ^ rotate_right_64(e, 18U) ^
                rotate_right_64(e, 41U);
            const std::uint64_t choose = (e & f) ^ ((~e) & g);
            const std::uint64_t temp1 =
                h + sum1 + choose + kSha512Constants[index] + words[index];
            const std::uint64_t sum0 =
                rotate_right_64(a, 28U) ^ rotate_right_64(a, 34U) ^
                rotate_right_64(a, 39U);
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

    std::vector<std::uint8_t> digest;
    digest.reserve(is_384 ? 48U : 64U);
    const std::size_t words = is_384 ? 6U : 8U;
    for (std::size_t index = 0; index < words; ++index) {
        append_digest(digest, state[index]);
    }
    return digest;
}

}  // namespace

std::uint32_t crc32(ByteView data) {
    static const std::array<std::uint32_t, 256> table = []() {
        std::array<std::uint32_t, 256> values{};
        for (std::uint32_t index = 0; index < 256U; ++index) {
            std::uint32_t value = index;
            for (unsigned bit = 0; bit < 8U; ++bit) {
                value = (value & 1U) != 0U
                            ? static_cast<std::uint32_t>(0xEDB88320U ^ (value >> 1U))
                            : static_cast<std::uint32_t>(value >> 1U);
            }
            values[index] = value;
        }
        return values;
    }();

    std::uint32_t value = 0xFFFFFFFFU;
    for (std::size_t index = 0; index < data.size; ++index) {
        value = table[(value ^ data.data[index]) & 0xFFU] ^ (value >> 8U);
    }
    return value ^ 0xFFFFFFFFU;
}

bool decode_base64(const std::string& input, std::vector<std::uint8_t>& output) {
    output.clear();
    if (input.size() % 4U != 0U) {
        return false;
    }

    auto value_of = [](char character) -> int {
        if (character >= 'A' && character <= 'Z') {
            return character - 'A';
        }
        if (character >= 'a' && character <= 'z') {
            return character - 'a' + 26;
        }
        if (character >= '0' && character <= '9') {
            return character - '0' + 52;
        }
        if (character == '+') {
            return 62;
        }
        if (character == '/') {
            return 63;
        }
        return -1;
    };

    output.reserve((input.size() / 4U) * 3U);
    for (std::size_t index = 0; index < input.size(); index += 4U) {
        const char c0 = input[index];
        const char c1 = input[index + 1U];
        const char c2 = input[index + 2U];
        const char c3 = input[index + 3U];
        const bool last = index + 4U == input.size();
        const int v0 = value_of(c0);
        const int v1 = value_of(c1);
        const int v2 = c2 == '=' ? -2 : value_of(c2);
        const int v3 = c3 == '=' ? -2 : value_of(c3);

        if (v0 < 0 || v1 < 0 || v2 == -1 || v3 == -1) {
            return false;
        }
        if (!last && (v2 == -2 || v3 == -2)) {
            return false;
        }
        if (v2 == -2 && v3 != -2) {
            return false;
        }

        const std::uint32_t packed =
            (static_cast<std::uint32_t>(v0) << 18U) |
            (static_cast<std::uint32_t>(v1) << 12U) |
            (static_cast<std::uint32_t>(v2 == -2 ? 0 : v2) << 6U) |
            static_cast<std::uint32_t>(v3 == -2 ? 0 : v3);
        output.push_back(static_cast<std::uint8_t>((packed >> 16U) & 0xFFU));
        if (v2 != -2) {
            output.push_back(static_cast<std::uint8_t>((packed >> 8U) & 0xFFU));
        }
        if (v3 != -2) {
            output.push_back(static_cast<std::uint8_t>(packed & 0xFFU));
        }
    }
    return true;
}

std::string encode_base64(ByteView input) {
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string output;
    output.reserve(((input.size + 2U) / 3U) * 4U);
    for (std::size_t index = 0; index < input.size; index += 3U) {
        const std::size_t remaining = input.size - index;
        const std::uint32_t b0 = input.data[index];
        const std::uint32_t b1 = remaining > 1U ? input.data[index + 1U] : 0U;
        const std::uint32_t b2 = remaining > 2U ? input.data[index + 2U] : 0U;
        const std::uint32_t packed = (b0 << 16U) | (b1 << 8U) | b2;
        output.push_back(alphabet[(packed >> 18U) & 0x3FU]);
        output.push_back(alphabet[(packed >> 12U) & 0x3FU]);
        output.push_back(remaining > 1U ? alphabet[(packed >> 6U) & 0x3FU] : '=');
        output.push_back(remaining > 2U ? alphabet[packed & 0x3FU] : '=');
    }
    return output;
}

std::vector<std::uint8_t> hash_bytes(HashAlgorithm algorithm, ByteView data) {
    switch (algorithm) {
        case HashAlgorithm::Sha256:
            return sha256_impl(data);
        case HashAlgorithm::Sha384:
            return sha512_impl(data, true);
        case HashAlgorithm::Sha512:
            return sha512_impl(data, false);
    }
    return {};
}

std::size_t digest_size(HashAlgorithm algorithm) {
    switch (algorithm) {
        case HashAlgorithm::Sha256:
            return 32U;
        case HashAlgorithm::Sha384:
            return 48U;
        case HashAlgorithm::Sha512:
            return 64U;
    }
    return 0U;
}

bool constant_time_equal(ByteView left, ByteView right) {
    if (left.size != right.size) {
        return false;
    }
    std::uint8_t difference = 0;
    for (std::size_t index = 0; index < left.size; ++index) {
        difference = static_cast<std::uint8_t>(
            difference | static_cast<std::uint8_t>(left.data[index] ^ right.data[index]));
    }
    return difference == 0;
}

}  // namespace detail

std::vector<std::uint8_t> sha256(ByteView data) {
    return detail::hash_bytes(detail::HashAlgorithm::Sha256, data);
}

std::vector<std::uint8_t> sha384(ByteView data) {
    return detail::hash_bytes(detail::HashAlgorithm::Sha384, data);
}

std::vector<std::uint8_t> sha512(ByteView data) {
    return detail::hash_bytes(detail::HashAlgorithm::Sha512, data);
}

}  // namespace msixaudit
