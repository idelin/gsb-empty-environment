#include "eigrpsec/sha256.hpp"

#include <cstring>
#include <stdexcept>

namespace eigrpsec {

namespace {

constexpr uint32_t kRoundConstants[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
    0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
    0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
    0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

inline uint32_t rotateRight(uint32_t value, uint32_t bits) {
    return (value >> bits) | (value << (32u - bits));
}

inline uint32_t loadBe32(const uint8_t* pointer) {
    return (uint32_t(pointer[0]) << 24) | (uint32_t(pointer[1]) << 16) |
           (uint32_t(pointer[2]) << 8) | uint32_t(pointer[3]);
}

inline void storeBe32(uint8_t* pointer, uint32_t value) {
    pointer[0] = static_cast<uint8_t>(value >> 24);
    pointer[1] = static_cast<uint8_t>(value >> 16);
    pointer[2] = static_cast<uint8_t>(value >> 8);
    pointer[3] = static_cast<uint8_t>(value);
}

int hexValue(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

} // namespace

Sha256::Sha256() {
    state_[0] = 0x6a09e667u;
    state_[1] = 0xbb67ae85u;
    state_[2] = 0x3c6ef372u;
    state_[3] = 0xa54ff53au;
    state_[4] = 0x510e527fu;
    state_[5] = 0x9b05688cu;
    state_[6] = 0x1f83d9abu;
    state_[7] = 0x5be0cd19u;
}

void Sha256::compressBlock(const uint8_t block[64]) {
    uint32_t words[64];
    for (int index = 0; index < 16; ++index) {
        words[index] = loadBe32(block + index * 4);
    }
    for (int index = 16; index < 64; ++index) {
        const uint32_t x15 = words[index - 15];
        const uint32_t x2 = words[index - 2];
        const uint32_t sigma0 =
            rotateRight(x15, 7) ^ rotateRight(x15, 18) ^ (x15 >> 3);
        const uint32_t sigma1 =
            rotateRight(x2, 17) ^ rotateRight(x2, 19) ^ (x2 >> 10);
        words[index] = words[index - 16] + sigma0 + words[index - 7] + sigma1;
    }

    uint32_t a = state_[0];
    uint32_t b = state_[1];
    uint32_t c = state_[2];
    uint32_t d = state_[3];
    uint32_t e = state_[4];
    uint32_t f = state_[5];
    uint32_t g = state_[6];
    uint32_t h = state_[7];

    for (int index = 0; index < 64; ++index) {
        const uint32_t bigSigma1 =
            rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
        const uint32_t choose = (e & f) ^ ((~e) & g);
        const uint32_t temp1 = h + bigSigma1 + choose + kRoundConstants[index] + words[index];
        const uint32_t bigSigma0 =
            rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
        const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = bigSigma0 + majority;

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

void Sha256::update(const uint8_t* data, std::size_t length) {
    if (data == nullptr || length == 0) {
        return;
    }

    bitLength_ += static_cast<uint64_t>(length) * 8u;

    if (bufferLength_ != 0) {
        const std::size_t needed = 64u - bufferLength_;
        const std::size_t copied = needed < length ? needed : length;
        std::memcpy(buffer_ + bufferLength_, data, copied);
        bufferLength_ += copied;
        data += copied;
        length -= copied;
        if (bufferLength_ == 64) {
            compressBlock(buffer_);
            bufferLength_ = 0;
        }
    }

    while (length >= 64) {
        compressBlock(data);
        data += 64;
        length -= 64;
    }

    if (length != 0) {
        std::memcpy(buffer_, data, length);
        bufferLength_ = length;
    }
}

void Sha256::update(const std::vector<uint8_t>& data) {
    update(data.data(), data.size());
}

void Sha256::update(const std::string& data) {
    update(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

Sha256Digest Sha256::finalize() {
    const uint64_t totalBits = bitLength_;

    buffer_[bufferLength_++] = 0x80u;

    if (bufferLength_ > 56) {
        while (bufferLength_ < 64) {
            buffer_[bufferLength_++] = 0;
        }
        compressBlock(buffer_);
        bufferLength_ = 0;
    }

    while (bufferLength_ < 56) {
        buffer_[bufferLength_++] = 0;
    }

    for (int byte = 0; byte < 8; ++byte) {
        buffer_[56 + byte] =
            static_cast<uint8_t>((totalBits >> (56 - 8 * byte)) & 0xffu);
    }
    compressBlock(buffer_);

    Sha256Digest digest{};
    for (int index = 0; index < 8; ++index) {
        storeBe32(digest.data() + index * 4, state_[index]);
    }
    return digest;
}

Sha256Digest Sha256::hash(const uint8_t* data, std::size_t length) {
    Sha256 hasher;
    hasher.update(data, length);
    return hasher.finalize();
}

Sha256Digest Sha256::hash(const std::vector<uint8_t>& data) {
    return hash(data.data(), data.size());
}

Sha256Digest Sha256::hash(const std::string& data) {
    return hash(reinterpret_cast<const uint8_t*>(data.data()), data.size());
}

Sha256Digest hmacSha256(const uint8_t* key, std::size_t keyLength,
                         const uint8_t* message, std::size_t messageLength) {
    uint8_t normalizedKey[64] = {};
    if (keyLength > 64) {
        const Sha256Digest keyHash = Sha256::hash(key, keyLength);
        std::memcpy(normalizedKey, keyHash.data(), keyHash.size());
    } else if (keyLength != 0) {
        std::memcpy(normalizedKey, key, keyLength);
    }

    uint8_t innerPad[64];
    uint8_t outerPad[64];
    for (std::size_t index = 0; index < 64; ++index) {
        innerPad[index] = normalizedKey[index] ^ 0x36u;
        outerPad[index] = normalizedKey[index] ^ 0x5cu;
    }

    Sha256 innerHasher;
    innerHasher.update(innerPad, sizeof(innerPad));
    innerHasher.update(message, messageLength);
    const Sha256Digest innerDigest = innerHasher.finalize();

    Sha256 outerHasher;
    outerHasher.update(outerPad, sizeof(outerPad));
    outerHasher.update(innerDigest.data(), innerDigest.size());
    return outerHasher.finalize();
}

Sha256Digest hmacSha256(const std::vector<uint8_t>& key,
                         const std::vector<uint8_t>& message) {
    return hmacSha256(key.data(), key.size(), message.data(), message.size());
}

Sha256Digest hmacSha256(const std::string& key,
                       const std::vector<uint8_t>& message) {
    return hmacSha256(reinterpret_cast<const uint8_t*>(key.data()), key.size(),
                      message.data(), message.size());
}

bool constantTimeEqual(const uint8_t* left, const uint8_t* right, std::size_t length) {
    uint8_t difference = 0;
    for (std::size_t index = 0; index < length; ++index) {
        difference |= static_cast<uint8_t>(left[index] ^ right[index]);
    }
    return difference == 0;
}

bool constantTimeEqual(const Sha256Digest& left, const Sha256Digest& right) {
    return constantTimeEqual(left.data(), right.data(), left.size());
}

std::string toHex(const uint8_t* data, std::size_t length) {
    static const char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(length * 2);
    for (std::size_t index = 0; index < length; ++index) {
        result[index * 2] = digits[(data[index] >> 4) & 0x0f];
        result[index * 2 + 1] = digits[data[index] & 0x0f];
    }
    return result;
}

std::string toHex(const Sha256Digest& digest) {
    return toHex(digest.data(), digest.size());
}

std::string toHex(const std::vector<uint8_t>& data) {
    return toHex(data.data(), data.size());
}

std::vector<uint8_t> fromHex(const std::string& hex) {
    if ((hex.size() % 2) != 0) {
        throw std::invalid_argument("hex string has odd length");
    }
    std::vector<uint8_t> bytes;
    bytes.reserve(hex.size() / 2);
    for (std::size_t index = 0; index < hex.size(); index += 2) {
        const int high = hexValue(hex[index]);
        const int low = hexValue(hex[index + 1]);
        if (high < 0 || low < 0) {
            throw std::invalid_argument("hex string contains a non-hex character");
        }
        bytes.push_back(static_cast<uint8_t>((high << 4) | low));
    }
    return bytes;
}

} // namespace eigrpsec
