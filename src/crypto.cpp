#include "link16/crypto.hpp"

#include <algorithm>
#include <cstring>

namespace link16::crypto {

namespace {

constexpr uint32_t kSha256K[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u,
    0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
    0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
    0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
    0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au,
    0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

inline uint32_t rotateRight(uint32_t value, uint32_t amount) {
    return (value >> amount) | (value << (32u - amount));
}

} // namespace

void writeBe16(uint8_t* output, uint16_t value) {
    output[0] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    output[1] = static_cast<uint8_t>(value & 0xFFu);
}

void writeBe32(uint8_t* output, uint32_t value) {
    output[0] = static_cast<uint8_t>((value >> 24) & 0xFFu);
    output[1] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    output[2] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    output[3] = static_cast<uint8_t>(value & 0xFFu);
}

void writeBe64(uint8_t* output, uint64_t value) {
    for (uint32_t i = 0; i < 8; ++i) {
        output[i] = static_cast<uint8_t>((value >> (56 - 8 * i)) & 0xFFu);
    }
}

uint16_t readBe16(const uint8_t* input) {
    return static_cast<uint16_t>((static_cast<uint16_t>(input[0]) << 8) | input[1]);
}

uint32_t readBe32(const uint8_t* input) {
    return (static_cast<uint32_t>(input[0]) << 24) |
           (static_cast<uint32_t>(input[1]) << 16) |
           (static_cast<uint32_t>(input[2]) << 8) |
           static_cast<uint32_t>(input[3]);
}

uint64_t readBe64(const uint8_t* input) {
    uint64_t value = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        value = (value << 8) | static_cast<uint64_t>(input[i]);
    }
    return value;
}

Sha256::Sha256() : bitLength_(0), bufferLength_(0) {
    state_[0] = 0x6a09e667u;
    state_[1] = 0xbb67ae85u;
    state_[2] = 0x3c6ef372u;
    state_[3] = 0xa54ff53au;
    state_[4] = 0x510e527fu;
    state_[5] = 0x9b05688cu;
    state_[6] = 0x1f83d9abu;
    state_[7] = 0x5be0cd19u;
}

void Sha256::processBlock(const uint8_t* block) {
    uint32_t words[64];
    for (uint32_t i = 0; i < 16; ++i) {
        words[i] = readBe32(block + 4 * i);
    }
    for (uint32_t i = 16; i < 64; ++i) {
        const uint32_t s0 = rotateRight(words[i - 15], 7) ^
                            rotateRight(words[i - 15], 18) ^ (words[i - 15] >> 3);
        const uint32_t s1 = rotateRight(words[i - 2], 17) ^
                            rotateRight(words[i - 2], 19) ^ (words[i - 2] >> 10);
        words[i] = words[i - 16] + s0 + words[i - 7] + s1;
    }

    uint32_t a = state_[0];
    uint32_t b = state_[1];
    uint32_t c = state_[2];
    uint32_t d = state_[3];
    uint32_t e = state_[4];
    uint32_t f = state_[5];
    uint32_t g = state_[6];
    uint32_t h = state_[7];

    for (uint32_t i = 0; i < 64; ++i) {
        const uint32_t sigma1 = rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
        const uint32_t choose = (e & f) ^ (~e & g);
        const uint32_t temp1 = h + sigma1 + choose + kSha256K[i] + words[i];
        const uint32_t sigma0 = rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
        const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = sigma0 + majority;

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
    if (length == 0) {
        return;
    }
    bitLength_ += static_cast<uint64_t>(length) * 8u;

    if (bufferLength_ > 0) {
        const std::size_t needed = 64 - bufferLength_;
        const std::size_t copied = std::min(length, needed);
        std::memcpy(buffer_ + bufferLength_, data, copied);
        bufferLength_ += copied;
        data += copied;
        length -= copied;
        if (bufferLength_ == 64) {
            processBlock(buffer_);
            bufferLength_ = 0;
        }
    }

    while (length >= 64) {
        processBlock(data);
        data += 64;
        length -= 64;
    }

    if (length > 0) {
        std::memcpy(buffer_ + bufferLength_, data, length);
        bufferLength_ += length;
    }
}

void Sha256::finalize(std::array<uint8_t, 32>& digest) {
    buffer_[bufferLength_++] = 0x80;
    if (bufferLength_ > 56) {
        while (bufferLength_ < 64) {
            buffer_[bufferLength_++] = 0x00;
        }
        processBlock(buffer_);
        bufferLength_ = 0;
    }
    while (bufferLength_ < 56) {
        buffer_[bufferLength_++] = 0x00;
    }
    writeBe64(buffer_ + 56, bitLength_);
    processBlock(buffer_);

    for (uint32_t i = 0; i < 8; ++i) {
        writeBe32(digest.data() + 4 * i, state_[i]);
    }
}

std::array<uint8_t, 32> Sha256::hash(const uint8_t* data, std::size_t length) {
    Sha256 hasher;
    hasher.update(data, length);
    std::array<uint8_t, 32> digest{};
    hasher.finalize(digest);
    return digest;
}

std::array<uint8_t, 32> Sha256::hash(const std::vector<uint8_t>& data) {
    return hash(data.empty() ? nullptr : data.data(), data.size());
}

HmacSha256::HmacSha256(const uint8_t* key, std::size_t keyLength) {
    uint8_t keyBlock[64] = {};
    if (keyLength > 64) {
        const std::array<uint8_t, 32> shortened = Sha256::hash(key, keyLength);
        std::memcpy(keyBlock, shortened.data(), shortened.size());
    } else if (keyLength > 0) {
        std::memcpy(keyBlock, key, keyLength);
    }

    uint8_t innerPad[64];
    uint8_t outerPad[64];
    for (uint32_t i = 0; i < 64; ++i) {
        innerPad[i] = keyBlock[i] ^ 0x36;
        outerPad[i] = keyBlock[i] ^ 0x5C;
    }
    inner_.update(innerPad, 64);
    outer_.update(outerPad, 64);
}

HmacSha256::HmacSha256(const std::array<uint8_t, kKeySize>& key)
    : HmacSha256(key.data(), key.size()) {}

void HmacSha256::update(const uint8_t* data, std::size_t length) {
    inner_.update(data, length);
}

void HmacSha256::update(const std::vector<uint8_t>& data) {
    update(data.empty() ? nullptr : data.data(), data.size());
}

std::array<uint8_t, kTagSize> HmacSha256::finalize() {
    std::array<uint8_t, 32> innerDigest{};
    inner_.finalize(innerDigest);
    outer_.update(innerDigest.data(), innerDigest.size());
    std::array<uint8_t, kTagSize> tag{};
    outer_.finalize(tag);
    return tag;
}

bool constantTimeEqual(const uint8_t* a, const uint8_t* b, std::size_t length) {
    uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<uint8_t>(difference ^ static_cast<uint8_t>(a[i] ^ b[i]));
    }
    return difference == 0;
}

bool constantTimeEqual(const std::array<uint8_t, kTagSize>& a,
                      const std::array<uint8_t, kTagSize>& b) {
    return constantTimeEqual(a.data(), b.data(), a.size());
}

std::vector<uint8_t> ctrCrypt(const std::array<uint8_t, kKeySize>& key,
                              const uint8_t* domain, std::size_t domainLength,
                              uint64_t nonce, const std::vector<uint8_t>& input) {
    std::vector<uint8_t> output(input.size());
    std::size_t offset = 0;
    uint32_t counter = 0;

    while (offset < input.size()) {
        HmacSha256 keystream(key);
        if (domainLength > 0) {
            keystream.update(domain, domainLength);
        }
        uint8_t nonceBytes[8];
        writeBe64(nonceBytes, nonce);
        keystream.update(nonceBytes, sizeof(nonceBytes));
        uint8_t counterBytes[4];
        writeBe32(counterBytes, counter);
        keystream.update(counterBytes, sizeof(counterBytes));
        const std::array<uint8_t, kTagSize> block = keystream.finalize();

        const std::size_t blockLength = std::min<std::size_t>(kTagSize, input.size() - offset);
        for (std::size_t i = 0; i < blockLength; ++i) {
            output[offset + i] = static_cast<uint8_t>(input[offset + i] ^ block[i]);
        }
        offset += blockLength;
        ++counter;
    }
    return output;
}

} // namespace link16::crypto
