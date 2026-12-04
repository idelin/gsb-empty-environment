#include "eap_noob/eap_noob.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <random>

namespace eap_noob {

namespace {

constexpr std::uint32_t kSha256K[64] = {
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

std::uint32_t rotr(std::uint32_t value, unsigned int bits) {
    return (value >> bits) | (value << (32U - bits));
}

class Sha256Engine {
public:
    Sha256Engine() { reset(); }

    void reset() {
        state_ = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
                  0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
        bit_length_ = 0;
        buffer_length_ = 0;
        buffer_.fill(0);
    }

    void update(const std::uint8_t* data, std::size_t length) {
        bit_length_ += static_cast<std::uint64_t>(length) * 8U;
        for (std::size_t i = 0; i < length; ++i) {
            buffer_[buffer_length_++] = data[i];
            if (buffer_length_ == 64) {
                compress(buffer_.data());
                buffer_length_ = 0;
            }
        }
    }

    Bytes finalize() {
        buffer_[buffer_length_++] = 0x80U;
        if (buffer_length_ > 56) {
            while (buffer_length_ < 64) {
                buffer_[buffer_length_++] = 0;
            }
            compress(buffer_.data());
            buffer_length_ = 0;
        }
        while (buffer_length_ < 56) {
            buffer_[buffer_length_++] = 0;
        }
        for (int i = 0; i < 8; ++i) {
            buffer_[56 + i] =
                static_cast<std::uint8_t>((bit_length_ >> (56 - 8 * i)) & 0xffU);
        }
        compress(buffer_.data());

        Bytes digest(32);
        for (std::size_t i = 0; i < 8; ++i) {
            digest[i * 4] = static_cast<std::uint8_t>((state_[i] >> 24) & 0xffU);
            digest[i * 4 + 1] =
                static_cast<std::uint8_t>((state_[i] >> 16) & 0xffU);
            digest[i * 4 + 2] =
                static_cast<std::uint8_t>((state_[i] >> 8) & 0xffU);
            digest[i * 4 + 3] = static_cast<std::uint8_t>(state_[i] & 0xffU);
        }
        return digest;
    }

private:
    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::uint64_t bit_length_ = 0;
    std::size_t buffer_length_ = 0;

    void compress(const std::uint8_t* block) {
        std::array<std::uint32_t, 64> words{};
        for (int i = 0; i < 16; ++i) {
            words[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                       (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                       (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                       static_cast<std::uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            std::uint32_t sigma0 = rotr(words[i - 15], 7) ^ rotr(words[i - 15], 18) ^
                                   (words[i - 15] >> 3);
            std::uint32_t sigma1 = rotr(words[i - 2], 17) ^ rotr(words[i - 2], 19) ^
                                   (words[i - 2] >> 10);
            words[i] = words[i - 16] + sigma0 + words[i - 7] + sigma1;
        }

        std::uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
        std::uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
        for (int i = 0; i < 64; ++i) {
            std::uint32_t sum1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            std::uint32_t choice = (e & f) ^ ((~e) & g);
            std::uint32_t temp1 = h + sum1 + choice + kSha256K[i] + words[i];
            std::uint32_t sum0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            std::uint32_t temp2 = sum0 + majority;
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
};

Bytes sha256Span(const std::uint8_t* data, std::size_t length) {
    Sha256Engine engine;
    engine.update(data, length);
    return engine.finalize();
}

int base64UrlValue(char ch) {
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '-') return 62;
    if (ch == '_') return 63;
    return -1;
}

}  // namespace

Status Status::success() { return Status{ErrorCode::Ok, {}}; }

Status Status::failure(ErrorCode code, std::string detail) {
    return Status{code, std::move(detail)};
}

Bytes sha256(const Bytes& data) {
    return sha256Span(data.data(), data.size());
}

Bytes sha256(std::string_view data) {
    return sha256Span(reinterpret_cast<const std::uint8_t*>(data.data()), data.size());
}

Bytes hmacSha256(const Bytes& key, const Bytes& message) {
    constexpr std::size_t kBlockSize = 64;
    Bytes normalized_key = key;
    if (normalized_key.size() > kBlockSize) {
        normalized_key = sha256(normalized_key);
    }
    normalized_key.resize(kBlockSize, 0);

    Bytes ipad(kBlockSize), opad(kBlockSize);
    for (std::size_t i = 0; i < kBlockSize; ++i) {
        ipad[i] = normalized_key[i] ^ 0x36U;
        opad[i] = normalized_key[i] ^ 0x5cU;
    }

    Bytes inner_input;
    inner_input.reserve(kBlockSize + message.size());
    inner_input.insert(inner_input.end(), ipad.begin(), ipad.end());
    inner_input.insert(inner_input.end(), message.begin(), message.end());
    Bytes inner_digest = sha256(inner_input);

    Bytes outer_input;
    outer_input.reserve(kBlockSize + inner_digest.size());
    outer_input.insert(outer_input.end(), opad.begin(), opad.end());
    outer_input.insert(outer_input.end(), inner_digest.begin(), inner_digest.end());
    return sha256(outer_input);
}

Bytes hmacSha256(std::string_view key, std::string_view message) {
    Bytes key_bytes(key.begin(), key.end());
    Bytes message_bytes(message.begin(), message.end());
    return hmacSha256(key_bytes, message_bytes);
}

bool constantTimeEqual(const Bytes& left, const Bytes& right) {
    if (left.size() != right.size()) return false;
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        difference |= static_cast<std::uint8_t>(left[i] ^ right[i]);
    }
    return difference == 0;
}

bool constantTimeEqual(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < left.size(); ++i) {
        difference |= static_cast<std::uint8_t>(
            static_cast<unsigned char>(left[i]) ^
            static_cast<unsigned char>(right[i]));
    }
    return difference == 0;
}

std::string base64UrlEncode(const Bytes& data) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string result;
    result.reserve((data.size() * 8 + 5) / 6);
    std::uint32_t accumulator = 0;
    unsigned int bits = 0;
    for (std::uint8_t byte : data) {
        accumulator = (accumulator << 8) | byte;
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            result.push_back(alphabet[(accumulator >> bits) & 0x3FU]);
        }
    }
    if (bits > 0) {
        result.push_back(alphabet[(accumulator << (6 - bits)) & 0x3FU]);
    }
    return result;
}

Result<Bytes> base64UrlDecode(std::string_view text) {
    Result<Bytes> result;
    if (text.empty() || text.size() % 4 == 1) {
        result.status = Status::failure(ErrorCode::Base64Error,
                                       "invalid unpadded base64url length");
        return result;
    }

    Bytes output;
    output.reserve(text.size() * 3 / 4);
    std::uint32_t accumulator = 0;
    unsigned int bits = 0;
    for (char ch : text) {
        int value = base64UrlValue(ch);
        if (value < 0) {
            result.status = Status::failure(ErrorCode::Base64Error,
                                            "invalid base64url character");
            return result;
        }
        accumulator = (accumulator << 6) | static_cast<std::uint32_t>(value);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            output.push_back(static_cast<std::uint8_t>((accumulator >> bits) & 0xFFU));
        }
    }
    if (bits > 0 && ((accumulator & ((1U << bits) - 1U)) != 0)) {
        result.status = Status::failure(ErrorCode::Base64Error,
                                       "non-canonical base64url trailing bits");
        return result;
    }
    result.value = std::move(output);
    result.status = Status::success();
    return result;
}

Bytes randomBytes(std::size_t length) {
    Bytes result(length);
    std::random_device device;
    std::mt19937_64 engine(device());
    std::uniform_int_distribution<unsigned int> distribution(0, 255);
    for (std::size_t i = 0; i < length; ++i) {
        result[i] = static_cast<std::uint8_t>(distribution(engine));
    }
    return result;
}

int cryptosuiteRank(int suite) {
    switch (static_cast<Cryptosuite>(suite)) {
        case Cryptosuite::X25519Sha256: return 100;
        case Cryptosuite::P256Sha256: return 101;
        default: return 0;
    }
}

bool isSupportedCryptosuite(int suite) {
    return suite == static_cast<int>(Cryptosuite::X25519Sha256) ||
           suite == static_cast<int>(Cryptosuite::P256Sha256);
}

}  // namespace eap_noob
