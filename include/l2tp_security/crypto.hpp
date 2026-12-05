#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace l2tpsec {

using Byte = std::uint8_t;
using ByteString = std::vector<Byte>;

inline std::uint16_t readBe16(const Byte* data) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[0]) << 8) |
                                      static_cast<std::uint16_t>(data[1]));
}

inline std::uint32_t readBe32(const Byte* data) {
    return (static_cast<std::uint32_t>(data[0]) << 24) |
           (static_cast<std::uint32_t>(data[1]) << 16) |
           (static_cast<std::uint32_t>(data[2]) << 8) |
           static_cast<std::uint32_t>(data[3]);
}

inline std::uint64_t readBe64(const Byte* data) {
    return (static_cast<std::uint64_t>(readBe32(data)) << 32) | readBe32(data + 4);
}

inline void writeBe16(Byte* data, std::uint16_t value) {
    data[0] = static_cast<Byte>(value >> 8);
    data[1] = static_cast<Byte>(value);
}

inline void writeBe32(Byte* data, std::uint32_t value) {
    data[0] = static_cast<Byte>(value >> 24);
    data[1] = static_cast<Byte>(value >> 16);
    data[2] = static_cast<Byte>(value >> 8);
    data[3] = static_cast<Byte>(value);
}

inline void writeBe64(Byte* data, std::uint64_t value) {
    writeBe32(data, static_cast<std::uint32_t>(value >> 32));
    writeBe32(data + 4, static_cast<std::uint32_t>(value));
}

inline ByteString encodeBe16(std::uint16_t value) {
    ByteString result(2);
    writeBe16(result.data(), value);
    return result;
}

inline ByteString encodeBe32(std::uint32_t value) {
    ByteString result(4);
    writeBe32(result.data(), value);
    return result;
}

inline ByteString encodeBe64(std::uint64_t value) {
    ByteString result(8);
    writeBe64(result.data(), value);
    return result;
}

inline bool constantTimeEqual(const Byte* left, const Byte* right, std::size_t length) {
    Byte difference = 0;
    for (std::size_t index = 0; index < length; ++index) {
        difference = static_cast<Byte>(difference | (left[index] ^ right[index]));
    }
    return difference == 0;
}

inline bool constantTimeEqual(const ByteString& left, const ByteString& right) {
    if (left.size() != right.size()) {
        return false;
    }
    return constantTimeEqual(left.data(), right.data(), left.size());
}

class Sha256 {
public:
    static constexpr std::size_t kDigestSize = 32;
    static constexpr std::size_t kBlockSize = 64;

    Sha256() {
        state_ = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
                  0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
    }

    void update(const Byte* data, std::size_t length) {
        bitLength_ += static_cast<std::uint64_t>(length) * 8U;
        while (length > 0) {
            const std::size_t available = kBlockSize - bufferLength_;
            const std::size_t copied = length < available ? length : available;
            for (std::size_t index = 0; index < copied; ++index) {
                buffer_[bufferLength_ + index] = data[index];
            }
            bufferLength_ += copied;
            data += copied;
            length -= copied;
            if (bufferLength_ == kBlockSize) {
                compress(buffer_.data());
                bufferLength_ = 0;
            }
        }
    }

    void update(const ByteString& data) {
        update(data.data(), data.size());
    }

    ByteString finalize() {
        buffer_[bufferLength_++] = 0x80;
        if (bufferLength_ > 56) {
            while (bufferLength_ < kBlockSize) {
                buffer_[bufferLength_++] = 0;
            }
            compress(buffer_.data());
            bufferLength_ = 0;
        }
        while (bufferLength_ < 56) {
            buffer_[bufferLength_++] = 0;
        }
        for (int index = 0; index < 8; ++index) {
            buffer_[56 + index] =
                static_cast<Byte>(bitLength_ >> (56 - static_cast<unsigned>(index) * 8));
        }
        compress(buffer_.data());

        ByteString digest(kDigestSize);
        for (std::size_t index = 0; index < 8; ++index) {
            writeBe32(digest.data() + index * 4, state_[index]);
        }
        reset();
        return digest;
    }

    static ByteString hash(const Byte* data, std::size_t length) {
        Sha256 hasher;
        hasher.update(data, length);
        return hasher.finalize();
    }

    static ByteString hash(const ByteString& data) {
        return hash(data.data(), data.size());
    }

private:
    static std::uint32_t rotateRight(std::uint32_t value, unsigned count) {
        return (value >> count) | (value << (32 - count));
    }

    void compress(const Byte* block) {
        static constexpr std::array<std::uint32_t, 64> kRoundConstants = {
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

        std::array<std::uint32_t, 64> words{};
        for (std::size_t index = 0; index < 16; ++index) {
            words[index] = readBe32(block + index * 4);
        }
        for (std::size_t index = 16; index < 64; ++index) {
            const std::uint32_t x = words[index - 15];
            const std::uint32_t y = words[index - 2];
            const std::uint32_t sigma0 = rotateRight(x, 7) ^ rotateRight(x, 18) ^ (x >> 3);
            const std::uint32_t sigma1 = rotateRight(y, 17) ^ rotateRight(y, 19) ^ (y >> 10);
            words[index] = words[index - 16] + sigma0 + words[index - 7] + sigma1;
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
            const std::uint32_t sigma1 =
                rotateRight(e, 6) ^ rotateRight(e, 11) ^ rotateRight(e, 25);
            const std::uint32_t choice = (e & f) ^ (~e & g);
            const std::uint32_t temporary1 = h + sigma1 + choice + kRoundConstants[index] + words[index];
            const std::uint32_t sigma0 =
                rotateRight(a, 2) ^ rotateRight(a, 13) ^ rotateRight(a, 22);
            const std::uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temporary2 = sigma0 + majority;

            h = g;
            g = f;
            f = e;
            e = d + temporary1;
            d = c;
            c = b;
            b = a;
            a = temporary1 + temporary2;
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

    void reset() {
        state_ = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
                  0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
        bitLength_ = 0;
        bufferLength_ = 0;
        buffer_.fill(0);
    }

    std::array<std::uint32_t, 8> state_{};
    std::uint64_t bitLength_ = 0;
    std::size_t bufferLength_ = 0;
    std::array<Byte, kBlockSize> buffer_{};
};

inline ByteString hmacSha256(const ByteString& key, const ByteString& message) {
    ByteString normalizedKey = key;
    if (normalizedKey.size() > Sha256::kBlockSize) {
        normalizedKey = Sha256::hash(normalizedKey);
    }
    normalizedKey.resize(Sha256::kBlockSize, 0);

    ByteString innerPadding(Sha256::kBlockSize);
    ByteString outerPadding(Sha256::kBlockSize);
    for (std::size_t index = 0; index < Sha256::kBlockSize; ++index) {
        innerPadding[index] = static_cast<Byte>(normalizedKey[index] ^ 0x36);
        outerPadding[index] = static_cast<Byte>(normalizedKey[index] ^ 0x5c);
    }

    Sha256 innerHasher;
    innerHasher.update(innerPadding);
    innerHasher.update(message);
    const ByteString innerDigest = innerHasher.finalize();

    Sha256 outerHasher;
    outerHasher.update(outerPadding);
    outerHasher.update(innerDigest);
    return outerHasher.finalize();
}

} // namespace l2tpsec
