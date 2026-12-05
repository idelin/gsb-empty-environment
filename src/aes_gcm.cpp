#include "cansec/cansec.hpp"

#include <algorithm>
#include <cstring>

namespace cansec {

namespace {

constexpr std::uint8_t kAesSbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16
};

constexpr std::uint8_t kRcon[11] = {
    0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36
};

std::uint32_t loadBe32(const Byte* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

void storeBe32(Byte* p, std::uint32_t value) noexcept {
    p[0] = static_cast<Byte>((value >> 24) & 0xFFu);
    p[1] = static_cast<Byte>((value >> 16) & 0xFFu);
    p[2] = static_cast<Byte>((value >> 8) & 0xFFu);
    p[3] = static_cast<Byte>(value & 0xFFu);
}

void storeBe64(Byte* p, std::uint64_t value) noexcept {
    for (int i = 7; i >= 0; --i) {
        p[i] = static_cast<Byte>(value & 0xFFu);
        value >>= 8;
    }
}

Byte xtime(Byte value) noexcept {
    unsigned result = static_cast<unsigned>(value);
    result = (result << 1) & 0xFFu;
    if ((value & 0x80u) != 0) {
        result ^= 0x1Bu;
    }
    return static_cast<Byte>(result);
}

std::uint32_t subWord(std::uint32_t word) noexcept {
    return (static_cast<std::uint32_t>(kAesSbox[(word >> 24) & 0xFFu]) << 24) |
           (static_cast<std::uint32_t>(kAesSbox[(word >> 16) & 0xFFu]) << 16) |
           (static_cast<std::uint32_t>(kAesSbox[(word >> 8) & 0xFFu]) << 8) |
           static_cast<std::uint32_t>(kAesSbox[word & 0xFFu]);
}

// AES block encryption (encryption direction only; GCM needs only the forward cipher).
class AesBlockCipher {
public:
    explicit AesBlockCipher(const ByteVec& key) {
        const std::size_t keyBytes = key.size();
        if (keyBytes != 16 && keyBytes != 24 && keyBytes != 32) {
            valid_ = false;
            return;
        }
        valid_ = true;
        const int nk = static_cast<int>(keyBytes / 4);
        rounds_ = nk + 6;
        const int totalWords = 4 * (rounds_ + 1);

        std::array<std::uint32_t, 60> words{};
        for (int i = 0; i < nk; ++i) {
            words[static_cast<std::size_t>(i)] =
                loadBe32(key.data() + static_cast<std::size_t>(4) * static_cast<std::size_t>(i));
        }
        for (int i = nk; i < totalWords; ++i) {
            std::uint32_t temp = words[static_cast<std::size_t>(i - 1)];
            if (i % nk == 0) {
                temp = (temp << 8) | (temp >> 24);  // RotWord
                temp = subWord(temp);
                temp ^= static_cast<std::uint32_t>(kRcon[i / nk]) << 24;
            } else if (nk > 6 && i % nk == 4) {
                temp = subWord(temp);
            }
            words[static_cast<std::size_t>(i)] =
                words[static_cast<std::size_t>(i - nk)] ^ temp;
        }

        roundKey_.assign(static_cast<std::size_t>(16) * static_cast<std::size_t>(rounds_ + 1), 0);
        for (int i = 0; i < totalWords; ++i) {
            storeBe32(roundKey_.data() + static_cast<std::size_t>(4) * static_cast<std::size_t>(i),
                      words[static_cast<std::size_t>(i)]);
        }
    }

    bool valid() const noexcept { return valid_; }

    void encryptBlock(const Byte input[16], Byte output[16]) const {
        Byte state[16];
        std::memcpy(state, input, 16);

        addRoundKey(state, 0);
        for (int round = 1; round < rounds_; ++round) {
            subBytes(state);
            shiftRows(state);
            mixColumns(state);
            addRoundKey(state, round);
        }
        subBytes(state);
        shiftRows(state);
        addRoundKey(state, rounds_);

        std::memcpy(output, state, 16);
    }

private:
    void addRoundKey(Byte state[16], int round) const {
        const Byte* keyRound = roundKey_.data() + static_cast<std::size_t>(16 * round);
        for (int i = 0; i < 16; ++i) {
            state[i] = static_cast<Byte>(state[i] ^ keyRound[i]);
        }
    }

    static void subBytes(Byte state[16]) {
        for (int i = 0; i < 16; ++i) {
            state[i] = kAesSbox[state[i]];
        }
    }

    static void shiftRows(Byte state[16]) {
        Byte shifted[16];
        std::memcpy(shifted, state, 16);
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                state[row + 4 * col] = shifted[row + 4 * ((col + row) & 0x03)];
            }
        }
    }

    static void mixColumns(Byte state[16]) {
        for (int col = 0; col < 4; ++col) {
            Byte* column = state + 4 * col;
            const Byte a0 = column[0];
            const Byte a1 = column[1];
            const Byte a2 = column[2];
            const Byte a3 = column[3];
            column[0] = static_cast<Byte>(xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3);
            column[1] = static_cast<Byte>(a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3);
            column[2] = static_cast<Byte>(a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3));
            column[3] = static_cast<Byte>((xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3));
        }
    }

    bool valid_ = false;
    int rounds_ = 10;
    ByteVec roundKey_;
};

// GCM GF(2^128) multiplication with the GCM reflected bit convention and reduction
// polynomial x^128 + x^7 + x^2 + x + 1 (reduction constant 0xE1 in the first byte).
void gf128Multiply(const Byte x[16], const Byte h[16], Byte product[16]) {
    Byte z[16] = {};
    Byte v[16];
    std::memcpy(v, h, 16);

    for (int byteIndex = 0; byteIndex < 16; ++byteIndex) {
        for (int bit = 7; bit >= 0; --bit) {
            if (((x[byteIndex] >> bit) & 0x01u) != 0) {
                for (int i = 0; i < 16; ++i) {
                    z[i] = static_cast<Byte>(z[i] ^ v[i]);
                }
            }
            const Byte lowBit = static_cast<Byte>(v[15] & 0x01u);
            for (int i = 15; i > 0; --i) {
                v[i] = static_cast<Byte>((v[i] >> 1) | (v[i - 1] << 7));
            }
            v[0] = static_cast<Byte>(v[0] >> 1);
            if (lowBit != 0) {
                v[0] = static_cast<Byte>(v[0] ^ 0xE1u);
            }
        }
    }
    std::memcpy(product, z, 16);
}

// GHASH over AAD, ciphertext and the length block. Returns the raw GHASH value.
void ghash(const Byte h[16], const ByteVec& aad, const ByteVec& ciphertext, Byte result[16]) {
    Byte x[16] = {};

    auto absorb = [&](const Byte* data, std::size_t length) {
        std::size_t offset = 0;
        while (offset < length) {
            Byte block[16] = {};
            const std::size_t chunk = std::min<std::size_t>(16, length - offset);
            std::memcpy(block, data + offset, chunk);
            for (int i = 0; i < 16; ++i) {
                x[i] = static_cast<Byte>(x[i] ^ block[i]);
            }
            Byte multiplied[16];
            gf128Multiply(x, h, multiplied);
            std::memcpy(x, multiplied, 16);
            offset += chunk;
        }
    };

    absorb(aad.data(), aad.size());
    absorb(ciphertext.data(), ciphertext.size());

    Byte lengthBlock[16] = {};
    storeBe64(lengthBlock + 0, static_cast<std::uint64_t>(aad.size()) * 8u);
    storeBe64(lengthBlock + 8, static_cast<std::uint64_t>(ciphertext.size()) * 8u);
    for (int i = 0; i < 16; ++i) {
        x[i] = static_cast<Byte>(x[i] ^ lengthBlock[i]);
    }
    gf128Multiply(x, h, result);
}

void incrementCounter(Byte counter[16]) {
    storeBe32(counter + 12, loadBe32(counter + 12) + 1u);
}

// AES-CTR keystream starting at inc32(J0); output length equals input length.
void ctrCrypt(const AesBlockCipher& cipher,
              const Byte j0[16],
              const Byte* input,
              std::size_t length,
              Byte* output) {
    Byte counter[16];
    std::memcpy(counter, j0, 16);
    incrementCounter(counter);

    std::size_t offset = 0;
    Byte keystream[16];
    while (offset < length) {
        cipher.encryptBlock(counter, keystream);
        const std::size_t chunk = std::min<std::size_t>(16, length - offset);
        for (std::size_t i = 0; i < chunk; ++i) {
            output[offset + i] = static_cast<Byte>(input[offset + i] ^ keystream[i]);
        }
        offset += chunk;
        incrementCounter(counter);
    }
}

bool constantTimeEqual(const Byte* a, const Byte* b, std::size_t length) {
    std::uint8_t difference = 0;
    for (std::size_t i = 0; i < length; ++i) {
        difference = static_cast<std::uint8_t>(difference ^ a[i] ^ b[i]);
    }
    return difference == 0;
}

void makeJ0(const GcmNonce& nonce, Byte j0[16]) {
    std::memcpy(j0, nonce.data(), 12);
    j0[12] = 0x00;
    j0[13] = 0x00;
    j0[14] = 0x00;
    j0[15] = 0x01;
}

}  // namespace

bool AesGcmAead::seal(const ByteVec& key,
                      const GcmNonce& nonce,
                      const ByteVec& aad,
                      const ByteVec& plaintext,
                      ByteVec& ciphertext,
                      AuthTag& tag) const {
    const AesBlockCipher cipher(key);
    if (!cipher.valid()) {
        return false;
    }

    Byte j0[16];
    makeJ0(nonce, j0);

    ciphertext.resize(plaintext.size());
    if (!plaintext.empty()) {
        ctrCrypt(cipher, j0, plaintext.data(), plaintext.size(), ciphertext.data());
    }

    Byte hashSubkey[16];
    const Byte zeroBlock[16] = {};
    cipher.encryptBlock(zeroBlock, hashSubkey);

    Byte ghashValue[16];
    ghash(hashSubkey, aad, ciphertext, ghashValue);

    Byte j0Mask[16];
    cipher.encryptBlock(j0, j0Mask);
    for (std::size_t i = 0; i < CANSEC_TAG_SIZE; ++i) {
        tag[i] = static_cast<Byte>(ghashValue[i] ^ j0Mask[i]);
    }
    return true;
}

bool AesGcmAead::open(const ByteVec& key,
                      const GcmNonce& nonce,
                      const ByteVec& aad,
                      const ByteVec& ciphertext,
                      const AuthTag& tag,
                      ByteVec& plaintext) const {
    const AesBlockCipher cipher(key);
    if (!cipher.valid()) {
        return false;
    }

    Byte j0[16];
    makeJ0(nonce, j0);

    Byte hashSubkey[16];
    const Byte zeroBlock[16] = {};
    cipher.encryptBlock(zeroBlock, hashSubkey);

    Byte expectedTag[16];
    ghash(hashSubkey, aad, ciphertext, expectedTag);

    Byte j0Mask[16];
    cipher.encryptBlock(j0, j0Mask);
    for (std::size_t i = 0; i < CANSEC_TAG_SIZE; ++i) {
        expectedTag[i] = static_cast<Byte>(expectedTag[i] ^ j0Mask[i]);
    }

    if (!constantTimeEqual(expectedTag, tag.data(), CANSEC_TAG_SIZE)) {
        return false;
    }

    plaintext.resize(ciphertext.size());
    if (!ciphertext.empty()) {
        ctrCrypt(cipher, j0, ciphertext.data(), ciphertext.size(), plaintext.data());
    }
    return true;
}

}  // namespace cansec
