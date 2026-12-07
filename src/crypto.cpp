#include "eap_ikev2/crypto.hpp"

#include <algorithm>
#include <cstring>
#include <random>

namespace eap_ikev2 {

namespace {

constexpr std::uint32_t SHA256_K[64] = {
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
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
};

std::uint32_t rotr32(std::uint32_t value, unsigned int bits) {
    return (value >> bits) | (value << (32 - bits));
}

class Sha256State {
public:
    Sha256State() {
        state_ = {0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
                  0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
    }

    void update(const std::uint8_t* data, std::size_t length) {
        for (std::size_t i = 0; i < length; ++i) {
            buffer_[bufferLength_++] = data[i];
            if (bufferLength_ == 64) {
                compress(buffer_.data());
                bitLength_ += 512;
                bufferLength_ = 0;
            }
        }
    }

    Sha256Digest finalize() {
        std::uint64_t totalBits = bitLength_ + static_cast<std::uint64_t>(bufferLength_) * 8;
        buffer_[bufferLength_++] = 0x80;
        if (bufferLength_ > 56) {
            while (bufferLength_ < 64) buffer_[bufferLength_++] = 0;
            compress(buffer_.data());
            bufferLength_ = 0;
        }
        while (bufferLength_ < 56) buffer_[bufferLength_++] = 0;
        for (int i = 7; i >= 0; --i) {
            buffer_[bufferLength_++] = static_cast<std::uint8_t>((totalBits >> (i * 8)) & 0xff);
        }
        compress(buffer_.data());

        Sha256Digest digest{};
        for (std::size_t i = 0; i < 8; ++i) {
            digest[i * 4] = static_cast<std::uint8_t>(state_[i] >> 24);
            digest[i * 4 + 1] = static_cast<std::uint8_t>(state_[i] >> 16);
            digest[i * 4 + 2] = static_cast<std::uint8_t>(state_[i] >> 8);
            digest[i * 4 + 3] = static_cast<std::uint8_t>(state_[i]);
        }
        return digest;
    }

private:
    void compress(const std::uint8_t* block) {
        std::uint32_t words[64];
        for (int i = 0; i < 16; ++i) {
            words[i] = (static_cast<std::uint32_t>(block[i * 4]) << 24) |
                       (static_cast<std::uint32_t>(block[i * 4 + 1]) << 16) |
                       (static_cast<std::uint32_t>(block[i * 4 + 2]) << 8) |
                       static_cast<std::uint32_t>(block[i * 4 + 3]);
        }
        for (int i = 16; i < 64; ++i) {
            std::uint32_t s0 = rotr32(words[i - 15], 7) ^ rotr32(words[i - 15], 18) ^ (words[i - 15] >> 3);
            std::uint32_t s1 = rotr32(words[i - 2], 17) ^ rotr32(words[i - 2], 19) ^ (words[i - 2] >> 10);
            words[i] = words[i - 16] + s0 + words[i - 7] + s1;
        }

        std::uint32_t a = state_[0], b = state_[1], c = state_[2], d = state_[3];
        std::uint32_t e = state_[4], f = state_[5], g = state_[6], h = state_[7];
        for (int i = 0; i < 64; ++i) {
            std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            std::uint32_t ch = (e & f) ^ ((~e) & g);
            std::uint32_t temp1 = h + s1 + ch + SHA256_K[i] + words[i];
            std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            std::uint32_t temp2 = s0 + maj;
            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        state_[0] += a; state_[1] += b; state_[2] += c; state_[3] += d;
        state_[4] += e; state_[5] += f; state_[6] += g; state_[7] += h;
    }

    std::array<std::uint32_t, 8> state_{};
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t bufferLength_ = 0;
    std::uint64_t bitLength_ = 0;
};

constexpr std::uint8_t AES_SBOX[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

std::uint8_t aesGmul(std::uint8_t left, std::uint8_t right) {
    std::uint8_t result = 0;
    while (right != 0) {
        if (right & 1) result ^= left;
        bool high = (left & 0x80) != 0;
        left <<= 1;
        if (high) left ^= 0x1b;
        right >>= 1;
    }
    return result;
}

} // namespace

Sha256Digest sha256Digest(const std::uint8_t* data, std::size_t length) {
    Sha256State hash;
    hash.update(data, length);
    return hash.finalize();
}

Bytes sha256(const Bytes& data) {
    Sha256Digest digest = sha256Digest(data.data(), data.size());
    return Bytes(digest.begin(), digest.end());
}

void hmacSha256(const std::uint8_t* key, std::size_t keyLength,
                 const std::uint8_t* message, std::size_t messageLength,
                 std::uint8_t output[SHA256_DIGEST_LENGTH]) {
    constexpr std::size_t blockSize = 64;
    std::uint8_t normalizedKey[blockSize] = {};
    if (keyLength > blockSize) {
        Sha256Digest keyDigest = sha256Digest(key, keyLength);
        std::memcpy(normalizedKey, keyDigest.data(), keyDigest.size());
    } else {
        std::memcpy(normalizedKey, key, keyLength);
    }

    std::uint8_t ipad[blockSize];
    std::uint8_t opad[blockSize];
    for (std::size_t i = 0; i < blockSize; ++i) {
        ipad[i] = normalizedKey[i] ^ 0x36;
        opad[i] = normalizedKey[i] ^ 0x5c;
    }

    Sha256State inner;
    inner.update(ipad, blockSize);
    inner.update(message, messageLength);
    Sha256Digest innerDigest = inner.finalize();

    Sha256State outer;
    outer.update(opad, blockSize);
    outer.update(innerDigest.data(), innerDigest.size());
    Sha256Digest result = outer.finalize();
    std::memcpy(output, result.data(), SHA256_DIGEST_LENGTH);
}

Bytes hmacSha256(const Bytes& key, const Bytes& message) {
    Bytes output(SHA256_DIGEST_LENGTH);
    hmacSha256(key.data(), key.size(), message.data(), message.size(), output.data());
    return output;
}

Bytes hmacSha256Many(const Bytes& key, std::initializer_list<Bytes> parts) {
    Writer message;
    for (const Bytes& part : parts) message.writeBytes(part);
    return hmacSha256(key, message.bytes());
}

Bytes prfPlus(const Bytes& key, const Bytes& seed, std::size_t outputLength) {
    Bytes result;
    result.reserve(outputLength);
    Bytes previous;
    std::uint8_t counter = 1;
    while (result.size() < outputLength) {
        Writer input;
        input.writeBytes(previous);
        input.writeBytes(seed);
        input.writeU8(counter);
        Bytes block = hmacSha256(key, input.bytes());
        result.insert(result.end(), block.begin(), block.end());
        previous = std::move(block);
        ++counter;
        if (counter == 0) throw EngineError(ErrorCode::LengthOverflow, "PRF+ output too long");
    }
    result.resize(outputLength);
    return result;
}

Bytes RandomSource::randomBytes(std::size_t length) {
    Bytes result(length);
    fill(result.data(), result.size());
    return result;
}

void SystemRandom::fill(std::uint8_t* output, std::size_t length) {
    static thread_local std::random_device device;
    std::size_t offset = 0;
    while (offset < length) {
        std::uint32_t value = device();
        std::size_t chunk = std::min<std::size_t>(sizeof(value), length - offset);
        std::memcpy(output + offset, &value, chunk);
        offset += chunk;
    }
}

DeterministicRandom::DeterministicRandom(std::uint64_t seed) : state_(seed != 0 ? seed : 0x243f6a8885a308d3ULL) {}

std::uint64_t DeterministicRandom::nextU64() {
    std::uint64_t x = state_;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    state_ = x;
    return x;
}

void DeterministicRandom::fill(std::uint8_t* output, std::size_t length) {
    std::size_t offset = 0;
    while (offset < length) {
        std::uint64_t value = nextU64();
        std::size_t chunk = std::min<std::size_t>(sizeof(value), length - offset);
        for (std::size_t i = 0; i < chunk; ++i) {
            output[offset + i] = static_cast<std::uint8_t>((value >> (8 * i)) & 0xff);
        }
        offset += chunk;
    }
}

std::unique_ptr<RandomSource> makeSystemRandom() {
    return std::make_unique<SystemRandom>();
}

Aes256Cbc::Aes256Cbc(const Bytes& key) {
    if (key.size() != AES_256_KEY_LENGTH) {
        throw EngineError(ErrorCode::ConfigurationError, "AES-256 requires a 32-byte key");
    }
    for (std::size_t i = 0; i < 256; ++i) inverseSbox_[AES_SBOX[i]] = static_cast<std::uint8_t>(i);

    std::array<std::uint32_t, 8> keyWords{};
    for (int i = 0; i < 8; ++i) {
        keyWords[i] = (static_cast<std::uint32_t>(key[i * 4]) << 24) |
                      (static_cast<std::uint32_t>(key[i * 4 + 1]) << 16) |
                      (static_cast<std::uint32_t>(key[i * 4 + 2]) << 8) |
                      static_cast<std::uint32_t>(key[i * 4 + 3]);
    }

    constexpr std::uint8_t rcon[7] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40};
    roundKeys_.fill(0);
    for (int i = 0; i < 8; ++i) roundKeys_[i] = keyWords[i];

    for (int i = 8; i < 60; ++i) {
        std::uint32_t temp = roundKeys_[i - 1];
        if (i % 8 == 0) {
            temp = (temp << 8) | (temp >> 24);
            temp = (AES_SBOX[(temp >> 24) & 0xff] << 24) |
                   (AES_SBOX[(temp >> 16) & 0xff] << 16) |
                   (AES_SBOX[(temp >> 8) & 0xff] << 8) |
                   AES_SBOX[temp & 0xff];
            temp ^= static_cast<std::uint32_t>(rcon[i / 8 - 1]) << 24;
        } else if (i % 8 == 4) {
            temp = (AES_SBOX[(temp >> 24) & 0xff] << 24) |
                   (AES_SBOX[(temp >> 16) & 0xff] << 16) |
                   (AES_SBOX[(temp >> 8) & 0xff] << 8) |
                   AES_SBOX[temp & 0xff];
        }
        roundKeys_[i] = roundKeys_[i - 8] ^ temp;
    }
}

void Aes256Cbc::encryptBlock(const std::uint8_t input[AES_BLOCK_SIZE],
                             std::uint8_t output[AES_BLOCK_SIZE]) const {
    std::uint8_t state[AES_BLOCK_SIZE];
    std::memcpy(state, input, AES_BLOCK_SIZE);

    auto addRoundKey = [&](int round) {
        for (int i = 0; i < 16; ++i) {
            int word = round * 4 + i / 4;
            int byteInWord = 3 - (i % 4);
            state[i] ^= static_cast<std::uint8_t>((roundKeys_[word] >> (8 * byteInWord)) & 0xff);
        }
    };

    addRoundKey(0);
    for (int round = 1; round < 14; ++round) {
        for (std::uint8_t& byte : state) byte = AES_SBOX[byte];

        std::uint8_t shifted[AES_BLOCK_SIZE];
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                shifted[row + 4 * col] = state[row + 4 * ((col + row) % 4)];
            }
        }
        std::memcpy(state, shifted, sizeof(state));

        for (int col = 0; col < 4; ++col) {
            std::uint8_t a0 = state[0 + 4 * col];
            std::uint8_t a1 = state[1 + 4 * col];
            std::uint8_t a2 = state[2 + 4 * col];
            std::uint8_t a3 = state[3 + 4 * col];
            state[0 + 4 * col] = aesGmul(0x02, a0) ^ aesGmul(0x03, a1) ^ a2 ^ a3;
            state[1 + 4 * col] = a0 ^ aesGmul(0x02, a1) ^ aesGmul(0x03, a2) ^ a3;
            state[2 + 4 * col] = a0 ^ a1 ^ aesGmul(0x02, a2) ^ aesGmul(0x03, a3);
            state[3 + 4 * col] = aesGmul(0x03, a0) ^ a1 ^ a2 ^ aesGmul(0x02, a3);
        }
        addRoundKey(round);
    }

    for (std::uint8_t& byte : state) byte = AES_SBOX[byte];
    std::uint8_t shifted[AES_BLOCK_SIZE];
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            shifted[row + 4 * col] = state[row + 4 * ((col + row) % 4)];
        }
    }
    std::memcpy(state, shifted, sizeof(state));
    addRoundKey(14);
    std::memcpy(output, state, AES_BLOCK_SIZE);
}

void Aes256Cbc::decryptBlock(const std::uint8_t input[AES_BLOCK_SIZE],
                             std::uint8_t output[AES_BLOCK_SIZE]) const {
    std::uint8_t state[AES_BLOCK_SIZE];
    std::memcpy(state, input, AES_BLOCK_SIZE);

    auto addRoundKey = [&](int round) {
        for (int i = 0; i < 16; ++i) {
            int word = round * 4 + i / 4;
            int byteInWord = 3 - (i % 4);
            state[i] ^= static_cast<std::uint8_t>((roundKeys_[word] >> (8 * byteInWord)) & 0xff);
        }
    };

    addRoundKey(14);
    for (int round = 13; round >= 1; --round) {
        std::uint8_t shifted[AES_BLOCK_SIZE];
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                shifted[row + 4 * col] = state[row + 4 * ((col - row + 4) % 4)];
            }
        }
        std::memcpy(state, shifted, sizeof(state));

        for (std::uint8_t& byte : state) byte = inverseSbox_[byte];
        addRoundKey(round);

        for (int col = 0; col < 4; ++col) {
            std::uint8_t a0 = state[0 + 4 * col];
            std::uint8_t a1 = state[1 + 4 * col];
            std::uint8_t a2 = state[2 + 4 * col];
            std::uint8_t a3 = state[3 + 4 * col];
            state[0 + 4 * col] = aesGmul(0x0e, a0) ^ aesGmul(0x0b, a1) ^ aesGmul(0x0d, a2) ^ aesGmul(0x09, a3);
            state[1 + 4 * col] = aesGmul(0x09, a0) ^ aesGmul(0x0e, a1) ^ aesGmul(0x0b, a2) ^ aesGmul(0x0d, a3);
            state[2 + 4 * col] = aesGmul(0x0d, a0) ^ aesGmul(0x09, a1) ^ aesGmul(0x0e, a2) ^ aesGmul(0x0b, a3);
            state[3 + 4 * col] = aesGmul(0x0b, a0) ^ aesGmul(0x0d, a1) ^ aesGmul(0x09, a2) ^ aesGmul(0x0e, a3);
        }
    }

    std::uint8_t shifted[AES_BLOCK_SIZE];
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            shifted[row + 4 * col] = state[row + 4 * ((col - row + 4) % 4)];
        }
    }
    std::memcpy(state, shifted, sizeof(state));
    for (std::uint8_t& byte : state) byte = inverseSbox_[byte];
    addRoundKey(0);
    std::memcpy(output, state, AES_BLOCK_SIZE);
}

Bytes Aes256Cbc::encrypt(const Bytes& iv, const Bytes& plaintext) const {
    if (iv.size() != AES_BLOCK_SIZE) throw EngineError(ErrorCode::CryptoFailure, "AES-CBC IV must be 16 bytes");
    Bytes padded = plaintext;
    std::uint8_t padding = static_cast<std::uint8_t>(AES_BLOCK_SIZE - (padded.size() % AES_BLOCK_SIZE));
    padded.insert(padded.end(), padding, padding);

    Bytes ciphertext;
    ciphertext.resize(padded.size());
    std::uint8_t previous[AES_BLOCK_SIZE];
    std::memcpy(previous, iv.data(), AES_BLOCK_SIZE);
    for (std::size_t offset = 0; offset < padded.size(); offset += AES_BLOCK_SIZE) {
        std::uint8_t block[AES_BLOCK_SIZE];
        for (std::size_t i = 0; i < AES_BLOCK_SIZE; ++i) block[i] = padded[offset + i] ^ previous[i];
        std::uint8_t encrypted[AES_BLOCK_SIZE];
        encryptBlock(block, encrypted);
        std::memcpy(ciphertext.data() + offset, encrypted, AES_BLOCK_SIZE);
        std::memcpy(previous, encrypted, AES_BLOCK_SIZE);
    }
    return ciphertext;
}

Bytes Aes256Cbc::decrypt(const Bytes& iv, const Bytes& ciphertext) const {
    if (iv.size() != AES_BLOCK_SIZE || ciphertext.empty() || ciphertext.size() % AES_BLOCK_SIZE != 0) {
        throw EngineError(ErrorCode::CryptoFailure, "invalid AES-CBC ciphertext length");
    }
    Bytes plaintext(ciphertext.size());
    std::uint8_t previous[AES_BLOCK_SIZE];
    std::memcpy(previous, iv.data(), AES_BLOCK_SIZE);
    for (std::size_t offset = 0; offset < ciphertext.size(); offset += AES_BLOCK_SIZE) {
        std::uint8_t decrypted[AES_BLOCK_SIZE];
        decryptBlock(ciphertext.data() + offset, decrypted);
        for (std::size_t i = 0; i < AES_BLOCK_SIZE; ++i) plaintext[offset + i] = decrypted[i] ^ previous[i];
        std::memcpy(previous, ciphertext.data() + offset, AES_BLOCK_SIZE);
    }
    std::uint8_t padding = plaintext.back();
    if (padding == 0 || padding > AES_BLOCK_SIZE || padding > plaintext.size()) {
        throw EngineError(ErrorCode::CryptoFailure, "invalid PKCS#7 padding");
    }
    for (std::size_t i = plaintext.size() - padding; i < plaintext.size(); ++i) {
        if (plaintext[i] != padding) throw EngineError(ErrorCode::CryptoFailure, "invalid PKCS#7 padding");
    }
    plaintext.resize(plaintext.size() - padding);
    return plaintext;
}

bool isAllZero(const Bytes& data) {
    std::uint8_t accumulator = 0;
    for (std::uint8_t byte : data) accumulator |= byte;
    return accumulator == 0;
}

} // namespace eap_ikev2
