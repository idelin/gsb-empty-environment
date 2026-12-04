#include "sake/eap_sake.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <random>
#include <stdexcept>

namespace sake {
namespace {

constexpr std::uint32_t rotateRight(std::uint32_t value, std::uint32_t bits) {
    return (value >> bits) | (value << (32U - bits));
}

constexpr std::uint32_t rotateLeft(std::uint32_t value, std::uint32_t bits) {
    return (value << bits) | (value >> (32U - bits));
}

class Sha256State {
public:
    Sha256State()
        : state_{0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
                 0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U} {}

    void update(const std::uint8_t* data, std::size_t length) {
        totalLength_ += length;
        while (length > 0) {
            const std::size_t take = std::min(length, block_.size() - blockLength_);
            std::memcpy(block_.data() + blockLength_, data, take);
            blockLength_ += take;
            data += take;
            length -= take;
            if (blockLength_ == block_.size()) {
                transform(block_.data());
                blockLength_ = 0;
            }
        }
    }

    std::array<std::uint8_t, 32> finish() {
        const std::uint64_t totalBits = totalLength_ * 8U;
        padByte_[0] = 0x80;
        update(padByte_.data(), 1);
        padByte_[0] = 0;
        while (blockLength_ != 56) {
            update(padByte_.data(), 1);
        }
        for (int shift = 56; shift >= 0; shift -= 8) {
            const std::uint8_t byte =
                static_cast<std::uint8_t>(totalBits >>
                                          static_cast<std::uint32_t>(shift));
            update(&byte, 1);
        }

        std::array<std::uint8_t, 32> digest{};
        for (std::size_t index = 0; index < state_.size(); ++index) {
            digest[index * 4U] =
                static_cast<std::uint8_t>(state_[index] >> 24U);
            digest[index * 4U + 1U] =
                static_cast<std::uint8_t>(state_[index] >> 16U);
            digest[index * 4U + 2U] =
                static_cast<std::uint8_t>(state_[index] >> 8U);
            digest[index * 4U + 3U] =
                static_cast<std::uint8_t>(state_[index]);
        }
        return digest;
    }

private:
    void transform(const std::uint8_t* block) {
        static constexpr std::array<std::uint32_t, 64> k{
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

        std::array<std::uint32_t, 64> schedule{};
        for (std::size_t index = 0; index < 16; ++index) {
            schedule[index] =
                (static_cast<std::uint32_t>(block[index * 4U]) << 24U) |
                (static_cast<std::uint32_t>(block[index * 4U + 1U]) << 16U) |
                (static_cast<std::uint32_t>(block[index * 4U + 2U]) << 8U) |
                static_cast<std::uint32_t>(block[index * 4U + 3U]);
        }
        for (std::size_t index = 16; index < 64; ++index) {
            const std::uint32_t s0 =
                rotateRight(schedule[index - 15], 7) ^
                rotateRight(schedule[index - 15], 18) ^
                (schedule[index - 15] >> 3U);
            const std::uint32_t s1 =
                rotateRight(schedule[index - 2], 17) ^
                rotateRight(schedule[index - 2], 19) ^
                (schedule[index - 2] >> 10U);
            schedule[index] =
                schedule[index - 16] + s0 + schedule[index - 7] + s1;
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];
        std::uint32_t f = state_[5];
        std::uint32_t g = state_[6];
        std::uint32_t h = state_[7];

        for (std::size_t index = 0; index < 64; ++index) {
            const std::uint32_t sum1 =
                rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
            const std::uint32_t choose = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 =
                h + sum1 + choose + k[index] + schedule[index];
            const std::uint32_t sum0 =
                rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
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

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
        state_[5] += f;
        state_[6] += g;
        state_[7] += h;
    }

    std::array<std::uint32_t, 8> state_;
    std::array<std::uint8_t, 64> block_{};
    std::array<std::uint8_t, 1> padByte_{};
    std::size_t blockLength_ = 0;
    std::uint64_t totalLength_ = 0;
};

class Sha1State {
public:
    Sha1State()
        : state_{0x67452301U, 0xefcdab89U, 0x98badcfeU, 0x10325476U,
                 0xc3d2e1f0U} {}

    void update(const std::uint8_t* data, std::size_t length) {
        totalLength_ += length;
        while (length > 0) {
            const std::size_t take = std::min(length, block_.size() - blockLength_);
            std::memcpy(block_.data() + blockLength_, data, take);
            blockLength_ += take;
            data += take;
            length -= take;
            if (blockLength_ == block_.size()) {
                transform(block_.data());
                blockLength_ = 0;
            }
        }
    }

    std::array<std::uint8_t, 20> finish() {
        const std::uint64_t totalBits = totalLength_ * 8U;
        padByte_[0] = 0x80;
        update(padByte_.data(), 1);
        padByte_[0] = 0;
        while (blockLength_ != 56) {
            update(padByte_.data(), 1);
        }
        for (int shift = 56; shift >= 0; shift -= 8) {
            const std::uint8_t byte =
                static_cast<std::uint8_t>(totalBits >>
                                          static_cast<std::uint32_t>(shift));
            update(&byte, 1);
        }

        std::array<std::uint8_t, 20> digest{};
        for (std::size_t index = 0; index < state_.size(); ++index) {
            digest[index * 4U] =
                static_cast<std::uint8_t>(state_[index] >> 24U);
            digest[index * 4U + 1U] =
                static_cast<std::uint8_t>(state_[index] >> 16U);
            digest[index * 4U + 2U] =
                static_cast<std::uint8_t>(state_[index] >> 8U);
            digest[index * 4U + 3U] =
                static_cast<std::uint8_t>(state_[index]);
        }
        return digest;
    }

private:
    void transform(const std::uint8_t* block) {
        std::array<std::uint32_t, 80> schedule{};
        for (std::size_t index = 0; index < 16; ++index) {
            schedule[index] =
                (static_cast<std::uint32_t>(block[index * 4U]) << 24U) |
                (static_cast<std::uint32_t>(block[index * 4U + 1U]) << 16U) |
                (static_cast<std::uint32_t>(block[index * 4U + 2U]) << 8U) |
                static_cast<std::uint32_t>(block[index * 4U + 3U]);
        }
        for (std::size_t index = 16; index < 80; ++index) {
            schedule[index] =
                rotateLeft(schedule[index - 3] ^ schedule[index - 8] ^
                                schedule[index - 14] ^ schedule[index - 16],
                            1);
        }

        std::uint32_t a = state_[0];
        std::uint32_t b = state_[1];
        std::uint32_t c = state_[2];
        std::uint32_t d = state_[3];
        std::uint32_t e = state_[4];

        for (std::size_t index = 0; index < 80; ++index) {
            std::uint32_t function = 0;
            std::uint32_t constant = 0;
            if (index < 20) {
                function = (b & c) | ((~b) & d);
                constant = 0x5a827999U;
            } else if (index < 40) {
                function = b ^ c ^ d;
                constant = 0x6ed9eba1U;
            } else if (index < 60) {
                function = (b & c) | (b & d) | (c & d);
                constant = 0x8f1bbcdcU;
            } else {
                function = b ^ c ^ d;
                constant = 0xca62c1d6U;
            }
            const std::uint32_t temp =
                rotateLeft(a, 5) + function + e + constant + schedule[index];
            e = d;
            d = c;
            c = rotateLeft(b, 30);
            b = a;
            a = temp;
        }

        state_[0] += a;
        state_[1] += b;
        state_[2] += c;
        state_[3] += d;
        state_[4] += e;
    }

    std::array<std::uint32_t, 5> state_;
    std::array<std::uint8_t, 64> block_{};
    std::array<std::uint8_t, 1> padByte_{};
    std::size_t blockLength_ = 0;
    std::uint64_t totalLength_ = 0;
};

Bytes hmac(const Bytes& key, const Bytes& data, std::size_t blockSize,
           Bytes (*hash)(const Bytes&)) {
    Bytes normalizedKey = key;
    if (normalizedKey.size() > blockSize) {
        normalizedKey = hash(normalizedKey);
    }
    normalizedKey.resize(blockSize, 0);

    Bytes innerPad(blockSize);
    Bytes outerPad(blockSize);
    for (std::size_t index = 0; index < blockSize; ++index) {
        innerPad[index] = static_cast<std::uint8_t>(normalizedKey[index] ^ 0x36U);
        outerPad[index] = static_cast<std::uint8_t>(normalizedKey[index] ^ 0x5cU);
    }

    Bytes innerInput = innerPad;
    innerInput.insert(innerInput.end(), data.begin(), data.end());
    Bytes innerHash = hash(innerInput);

    Bytes outerInput = outerPad;
    outerInput.insert(outerInput.end(), innerHash.begin(), innerHash.end());
    return hash(outerInput);
}

constexpr std::array<std::uint8_t, 256> kAesSbox{
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5,
    0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
    0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc,
    0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a,
    0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
    0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b,
    0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85,
    0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
    0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17,
    0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88,
    0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
    0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9,
    0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6,
    0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
    0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94,
    0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68,
    0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

constexpr std::array<std::uint8_t, 256> kAesInverseSbox{
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38,
    0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
    0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87,
    0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
    0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d,
    0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2,
    0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
    0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16,
    0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
    0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda,
    0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a,
    0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
    0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02,
    0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
    0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea,
    0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85,
    0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
    0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89,
    0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
    0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20,
    0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31,
    0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
    0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d,
    0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
    0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0,
    0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26,
    0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d,
};

constexpr std::uint8_t xtime(std::uint8_t value) {
    return static_cast<std::uint8_t>((value << 1U) ^
                                     ((value & 0x80U) ? 0x1bU : 0x00U));
}

std::uint8_t multiply(std::uint8_t left, std::uint8_t right) {
    std::uint8_t result = 0;
    std::uint8_t a = left;
    std::uint8_t b = right;
    for (std::size_t index = 0; index < 8; ++index) {
        if ((b & 1U) != 0) {
            result ^= a;
        }
        a = xtime(a);
        b >>= 1U;
    }
    return result;
}

void expandKey(const std::uint8_t* key, std::array<std::uint8_t, 176>& roundKeys) {
    std::memcpy(roundKeys.data(), key, 16);
    std::uint8_t rcon = 0x01;
    std::size_t generated = 16;
    while (generated < roundKeys.size()) {
        std::array<std::uint8_t, 4> temp{
            roundKeys[generated - 4], roundKeys[generated - 3],
            roundKeys[generated - 2], roundKeys[generated - 1]};
        if (generated % 16 == 0) {
            const std::uint8_t first = temp[0];
            temp[0] = static_cast<std::uint8_t>(kAesSbox[temp[1]] ^ rcon);
            temp[1] = kAesSbox[temp[2]];
            temp[2] = kAesSbox[temp[3]];
            temp[3] = kAesSbox[first];
            rcon = xtime(rcon);
        }
        for (std::size_t index = 0; index < 4; ++index) {
            roundKeys[generated] =
                static_cast<std::uint8_t>(roundKeys[generated - 16] ^ temp[index]);
            ++generated;
        }
    }
}

void addRoundKey(std::array<std::uint8_t, 16>& state,
                 const std::array<std::uint8_t, 176>& roundKeys,
                 std::size_t round) {
    for (std::size_t index = 0; index < 16; ++index) {
        state[index] ^= roundKeys[round * 16U + index];
    }
}

void subBytes(std::array<std::uint8_t, 16>& state) {
    for (auto& byte : state) {
        byte = kAesSbox[byte];
    }
}

void inverseSubBytes(std::array<std::uint8_t, 16>& state) {
    for (auto& byte : state) {
        byte = kAesInverseSbox[byte];
    }
}

void shiftRows(std::array<std::uint8_t, 16>& state) {
    const std::array<std::uint8_t, 16> old = state;
    state[1] = old[5];
    state[5] = old[9];
    state[9] = old[13];
    state[13] = old[1];
    state[2] = old[10];
    state[6] = old[14];
    state[10] = old[2];
    state[14] = old[6];
    state[3] = old[15];
    state[7] = old[3];
    state[11] = old[7];
    state[15] = old[11];
}

void inverseShiftRows(std::array<std::uint8_t, 16>& state) {
    const std::array<std::uint8_t, 16> old = state;
    state[1] = old[13];
    state[5] = old[1];
    state[9] = old[5];
    state[13] = old[9];
    state[2] = old[10];
    state[6] = old[14];
    state[10] = old[2];
    state[14] = old[6];
    state[3] = old[7];
    state[7] = old[11];
    state[11] = old[15];
    state[15] = old[3];
}

void mixColumns(std::array<std::uint8_t, 16>& state) {
    for (std::size_t column = 0; column < 4; ++column) {
        const std::size_t offset = column * 4U;
        const std::uint8_t a0 = state[offset];
        const std::uint8_t a1 = state[offset + 1U];
        const std::uint8_t a2 = state[offset + 2U];
        const std::uint8_t a3 = state[offset + 3U];
        const std::uint8_t total =
            static_cast<std::uint8_t>(a0 ^ a1 ^ a2 ^ a3);
        const std::uint8_t first = a0;
        state[offset] =
            static_cast<std::uint8_t>(a0 ^ total ^ xtime(a0 ^ a1));
        state[offset + 1U] =
            static_cast<std::uint8_t>(a1 ^ total ^ xtime(a1 ^ a2));
        state[offset + 2U] =
            static_cast<std::uint8_t>(a2 ^ total ^ xtime(a2 ^ a3));
        state[offset + 3U] =
            static_cast<std::uint8_t>(a3 ^ total ^ xtime(a3 ^ first));
    }
}

void inverseMixColumns(std::array<std::uint8_t, 16>& state) {
    for (std::size_t column = 0; column < 4; ++column) {
        const std::size_t offset = column * 4U;
        const std::uint8_t a0 = state[offset];
        const std::uint8_t a1 = state[offset + 1U];
        const std::uint8_t a2 = state[offset + 2U];
        const std::uint8_t a3 = state[offset + 3U];
        state[offset] =
            static_cast<std::uint8_t>(multiply(a0, 14) ^ multiply(a1, 11) ^
                                      multiply(a2, 13) ^ multiply(a3, 9));
        state[offset + 1U] =
            static_cast<std::uint8_t>(multiply(a0, 9) ^ multiply(a1, 14) ^
                                      multiply(a2, 11) ^ multiply(a3, 13));
        state[offset + 2U] =
            static_cast<std::uint8_t>(multiply(a0, 13) ^ multiply(a1, 9) ^
                                      multiply(a2, 14) ^ multiply(a3, 11));
        state[offset + 3U] =
            static_cast<std::uint8_t>(multiply(a0, 11) ^ multiply(a1, 13) ^
                                      multiply(a2, 9) ^ multiply(a3, 14));
    }
}

void encryptBlock(const std::array<std::uint8_t, 176>& roundKeys,
                  const std::uint8_t* input, std::uint8_t* output) {
    std::array<std::uint8_t, 16> state{};
    std::memcpy(state.data(), input, state.size());
    addRoundKey(state, roundKeys, 0);
    for (std::size_t round = 1; round < 10; ++round) {
        subBytes(state);
        shiftRows(state);
        mixColumns(state);
        addRoundKey(state, roundKeys, round);
    }
    subBytes(state);
    shiftRows(state);
    addRoundKey(state, roundKeys, 10);
    std::memcpy(output, state.data(), state.size());
}

void decryptBlock(const std::array<std::uint8_t, 176>& roundKeys,
                  const std::uint8_t* input, std::uint8_t* output) {
    std::array<std::uint8_t, 16> state{};
    std::memcpy(state.data(), input, state.size());
    addRoundKey(state, roundKeys, 10);
    for (std::size_t round = 9; round > 0; --round) {
        inverseShiftRows(state);
        inverseSubBytes(state);
        addRoundKey(state, roundKeys, round);
        inverseMixColumns(state);
    }
    inverseShiftRows(state);
    inverseSubBytes(state);
    addRoundKey(state, roundKeys, 0);
    std::memcpy(output, state.data(), state.size());
}

void validateBlockInputs(const Bytes& key, const Bytes& iv, const Bytes& input) {
    if (key.size() != 16) {
        throw std::invalid_argument("AES-128 key must be exactly 16 bytes");
    }
    if (iv.size() != 16) {
        throw std::invalid_argument("AES-CBC IV must be exactly 16 bytes");
    }
    if (input.size() % 16 != 0) {
        throw std::invalid_argument("AES-CBC input must be a multiple of 16 bytes");
    }
}

}  // namespace

Bytes randomBytes(std::size_t size) {
    static std::mutex randomMutex;
    static std::random_device random;
    Bytes output(size);
    std::lock_guard<std::mutex> lock(randomMutex);
    for (auto& byte : output) {
        byte = static_cast<std::uint8_t>(random());
    }
    return output;
}

bool constantTimeEqual(const Bytes& lhs, const Bytes& rhs) {
    if (lhs.size() != rhs.size()) {
        return false;
    }
    volatile std::uint8_t difference = 0;
    for (std::size_t index = 0; index < lhs.size(); ++index) {
        difference = static_cast<std::uint8_t>(difference | (lhs[index] ^ rhs[index]));
    }
    return difference == 0;
}

Bytes sha256(const Bytes& data) {
    Sha256State state;
    state.update(data.data(), data.size());
    const auto digest = state.finish();
    return Bytes(digest.begin(), digest.end());
}

Bytes sha1(const Bytes& data) {
    Sha1State state;
    state.update(data.data(), data.size());
    const auto digest = state.finish();
    return Bytes(digest.begin(), digest.end());
}

Bytes hmacSha256(const Bytes& key, const Bytes& data) {
    return hmac(key, data, 64, sha256);
}

Bytes hmacSha1(const Bytes& key, const Bytes& data) {
    return hmac(key, data, 64, sha1);
}

Bytes aes128CbcEncrypt(const Bytes& key, const Bytes& iv, const Bytes& plaintext) {
    validateBlockInputs(key, iv, plaintext);
    std::array<std::uint8_t, 176> roundKeys{};
    expandKey(key.data(), roundKeys);

    Bytes ciphertext(plaintext.size());
    std::array<std::uint8_t, 16> previous{};
    std::memcpy(previous.data(), iv.data(), iv.size());
    for (std::size_t offset = 0; offset < plaintext.size(); offset += 16) {
        std::array<std::uint8_t, 16> block{};
        for (std::size_t index = 0; index < 16; ++index) {
            block[index] =
                static_cast<std::uint8_t>(plaintext[offset + index] ^
                                          previous[index]);
        }
        std::array<std::uint8_t, 16> encrypted{};
        encryptBlock(roundKeys, block.data(), encrypted.data());
        std::memcpy(ciphertext.data() + offset, encrypted.data(), encrypted.size());
        previous = encrypted;
    }
    return ciphertext;
}

Bytes aes128CbcDecrypt(const Bytes& key, const Bytes& iv, const Bytes& ciphertext) {
    validateBlockInputs(key, iv, ciphertext);
    std::array<std::uint8_t, 176> roundKeys{};
    expandKey(key.data(), roundKeys);

    Bytes plaintext(ciphertext.size());
    std::array<std::uint8_t, 16> previous{};
    std::memcpy(previous.data(), iv.data(), iv.size());
    for (std::size_t offset = 0; offset < ciphertext.size(); offset += 16) {
        std::array<std::uint8_t, 16> decrypted{};
        decryptBlock(roundKeys, ciphertext.data() + offset, decrypted.data());
        for (std::size_t index = 0; index < 16; ++index) {
            plaintext[offset + index] =
                static_cast<std::uint8_t>(decrypted[index] ^ previous[index]);
        }
        std::memcpy(previous.data(), ciphertext.data() + offset, previous.size());
    }
    return plaintext;
}

}  // namespace sake
