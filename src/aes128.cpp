#include "bissca/aes128.hpp"

#include <cstring>

namespace bissca {

namespace {

constexpr uint8_t SBOX[256] = {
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

constexpr uint8_t INV_SBOX[256] = {
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
    0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
    0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
    0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
    0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
    0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
    0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
    0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
    0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
    0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
    0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d
};

constexpr uint8_t RCON[10] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};

inline uint8_t xtime(uint8_t x) {
    return static_cast<uint8_t>((x << 1) ^ ((x & 0x80u) ? 0x1b : 0x00));
}

uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t result = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1u) result = static_cast<uint8_t>(result ^ a);
        bool high = (a & 0x80u) != 0;
        a = static_cast<uint8_t>(a << 1);
        if (high) a ^= 0x1b;
        b = static_cast<uint8_t>(b >> 1);
    }
    return result;
}

void addRoundKey(uint8_t state[16], const uint8_t* roundKey) {
    for (int i = 0; i < 16; ++i) state[i] ^= roundKey[i];
}

void subBytes(uint8_t state[16]) {
    for (int i = 0; i < 16; ++i) state[i] = SBOX[state[i]];
}

void invSubBytes(uint8_t state[16]) {
    for (int i = 0; i < 16; ++i) state[i] = INV_SBOX[state[i]];
}

// Flat layout: index = row + 4*column (column-major FIPS state).
void shiftRows(uint8_t s[16]) {
    uint8_t tmp[16];
    std::memcpy(tmp, s, 16);
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            s[r + 4 * c] = tmp[r + 4 * ((c + r) & 3)];
        }
    }
}

void invShiftRows(uint8_t s[16]) {
    uint8_t tmp[16];
    std::memcpy(tmp, s, 16);
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            s[r + 4 * c] = tmp[r + 4 * ((c - r + 4) & 3)];
        }
    }
}

void mixColumns(uint8_t s[16]) {
    for (int c = 0; c < 4; ++c) {
        uint8_t* col = s + 4 * c;
        uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
        uint8_t t = static_cast<uint8_t>(a0 ^ a1 ^ a2 ^ a3);
        uint8_t u = a0;
        col[0] = static_cast<uint8_t>(a0 ^ t ^ xtime(static_cast<uint8_t>(a0 ^ a1)));
        col[1] = static_cast<uint8_t>(a1 ^ t ^ xtime(static_cast<uint8_t>(a1 ^ a2)));
        col[2] = static_cast<uint8_t>(a2 ^ t ^ xtime(static_cast<uint8_t>(a2 ^ a3)));
        col[3] = static_cast<uint8_t>(a3 ^ t ^ xtime(static_cast<uint8_t>(a3 ^ u)));
    }
}

void invMixColumns(uint8_t s[16]) {
    for (int c = 0; c < 4; ++c) {
        uint8_t* col = s + 4 * c;
        uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
        col[0] = static_cast<uint8_t>(gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9));
        col[1] = static_cast<uint8_t>(gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13));
        col[2] = static_cast<uint8_t>(gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11));
        col[3] = static_cast<uint8_t>(gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14));
    }
}

void requireBlockSized(const Bytes& key, const Bytes& iv) {
    if (key.size() != Aes128::KEY_SIZE) {
        throwError(ErrorCode::CryptoError, "AES-128 key must be 16 bytes");
    }
    if (iv.size() != Aes128::BLOCK_SIZE) {
        throwError(ErrorCode::CryptoError, "AES-CBC IV must be 16 bytes");
    }
}

} // namespace

Aes128::Aes128(const Bytes& key) {
    if (key.size() != KEY_SIZE) throwError(ErrorCode::CryptoError, "AES-128 key must be 16 bytes");
    std::memcpy(roundKeys_, key.data(), KEY_SIZE);
    expandKey();
}

Aes128::Aes128(const uint8_t key[KEY_SIZE]) {
    std::memcpy(roundKeys_, key, KEY_SIZE);
    expandKey();
}

void Aes128::expandKey() {
    // 44 words (W0..W43); W0..W3 already hold the 16-byte key.
    for (int word = 4; word < 44; ++word) {
        const int prev = (word - 1) * 4;
        uint8_t temp[4] = {roundKeys_[prev], roundKeys_[prev + 1],
                           roundKeys_[prev + 2], roundKeys_[prev + 3]};
        if (word % 4 == 0) {
            uint8_t rotated[4] = {temp[1], temp[2], temp[3], temp[0]};
            for (int j = 0; j < 4; ++j) temp[j] = SBOX[rotated[j]];
            temp[0] ^= RCON[word / 4 - 1];
        }
        const int base = (word - 4) * 4;
        const int cur = word * 4;
        for (int j = 0; j < 4; ++j) {
            roundKeys_[cur + j] =
                static_cast<uint8_t>(roundKeys_[base + j] ^ temp[j]);
        }
    }
}

void Aes128::encryptBlock(const uint8_t in[BLOCK_SIZE], uint8_t out[BLOCK_SIZE]) const {
    uint8_t s[16];
    std::memcpy(s, in, 16);
    addRoundKey(s, roundKeys_);
    for (int round = 1; round <= 9; ++round) {
        subBytes(s);
        shiftRows(s);
        mixColumns(s);
        addRoundKey(s, roundKeys_ + 16 * round);
    }
    subBytes(s);
    shiftRows(s);
    addRoundKey(s, roundKeys_ + 160);
    std::memcpy(out, s, 16);
}

void Aes128::decryptBlock(const uint8_t in[BLOCK_SIZE], uint8_t out[BLOCK_SIZE]) const {
    uint8_t s[16];
    std::memcpy(s, in, 16);
    addRoundKey(s, roundKeys_ + 160);
    for (int round = 9; round >= 1; --round) {
        invShiftRows(s);
        invSubBytes(s);
        addRoundKey(s, roundKeys_ + 16 * round);
        invMixColumns(s);
    }
    invShiftRows(s);
    invSubBytes(s);
    addRoundKey(s, roundKeys_);
    std::memcpy(out, s, 16);
}

void aes128CbcEncryptBlocks(const Aes128& aes, const uint8_t* iv,
                            const uint8_t* in, size_t len, uint8_t* out) {
    if (len % 16 != 0) throwError(ErrorCode::CryptoError, "CBC input length not block aligned");
    uint8_t prev[16];
    std::memcpy(prev, iv, 16);
    for (size_t off = 0; off < len; off += 16) {
        uint8_t block[16];
        for (int i = 0; i < 16; ++i) block[i] = static_cast<uint8_t>(in[off + i] ^ prev[i]);
        aes.encryptBlock(block, out + off);
        std::memcpy(prev, out + off, 16);
    }
}

void aes128CbcDecryptBlocks(const Aes128& aes, const uint8_t* iv,
                            const uint8_t* in, size_t len, uint8_t* out) {
    if (len % 16 != 0) throwError(ErrorCode::CryptoError, "CBC input length not block aligned");
    uint8_t prev[16];
    std::memcpy(prev, iv, 16);
    for (size_t off = 0; off < len; off += 16) {
        uint8_t cipherBlock[16];
        std::memcpy(cipherBlock, in + off, 16);
        uint8_t plainBlock[16];
        aes.decryptBlock(cipherBlock, plainBlock);
        for (int i = 0; i < 16; ++i) out[off + i] = static_cast<uint8_t>(plainBlock[i] ^ prev[i]);
        std::memcpy(prev, cipherBlock, 16);
    }
}

Bytes aes128CbcEncrypt(const Bytes& key, const Bytes& iv, const Bytes& plaintext) {
    requireBlockSized(key, iv);
    Aes128 aes(key);
    size_t pad = 16 - (plaintext.size() % 16);
    Bytes padded = plaintext;
    padded.insert(padded.end(), pad, static_cast<uint8_t>(pad));
    Bytes ciphertext(padded.size());
    aes128CbcEncryptBlocks(aes, iv.data(), padded.data(), padded.size(), ciphertext.data());
    return ciphertext;
}

Bytes aes128CbcDecrypt(const Bytes& key, const Bytes& iv, const Bytes& ciphertext) {
    requireBlockSized(key, iv);
    if (ciphertext.empty() || ciphertext.size() % 16 != 0) {
        throwError(ErrorCode::CryptoError, "CBC ciphertext length invalid");
    }
    Aes128 aes(key);
    Bytes padded(ciphertext.size());
    aes128CbcDecryptBlocks(aes, iv.data(), ciphertext.data(), ciphertext.size(), padded.data());
    size_t pad = padded.back();
    if (pad == 0 || pad > 16 || pad > padded.size()) {
        throwError(ErrorCode::CryptoError, "invalid PKCS#7 padding");
    }
    for (size_t i = padded.size() - pad; i < padded.size(); ++i) {
        if (padded[i] != pad) throwError(ErrorCode::CryptoError, "invalid PKCS#7 padding");
    }
    padded.resize(padded.size() - pad);
    return padded;
}

Bytes aes128CbcCtsEncrypt(const Bytes& key, const Bytes& iv, const Bytes& plaintext) {
    requireBlockSized(key, iv);
    const size_t n = plaintext.size();
    if (n == 0) return {};
    if (n % 16 == 0) {
        Bytes out(n);
        Aes128 aes(key);
        aes128CbcEncryptBlocks(aes, iv.data(), plaintext.data(), n, out.data());
        return out;
    }
    if (n < 16) throwError(ErrorCode::PayloadTooShort, "CTS requires at least one AES block");

    Aes128 aes(key);
    const size_t r = n % 16;
    const size_t q = n / 16;
    const size_t prefixLen = (q - 1) * 16;

    Bytes out(n);
    if (prefixLen > 0) {
        aes128CbcEncryptBlocks(aes, iv.data(), plaintext.data(), prefixLen, out.data());
    }

    const uint8_t* prev = (q == 1) ? iv.data() : out.data() + (q - 2) * 16;
    uint8_t x[16];
    uint8_t e[16];
    const uint8_t* lastFull = plaintext.data() + (q - 1) * 16;
    for (int i = 0; i < 16; ++i) x[i] = static_cast<uint8_t>(lastFull[i] ^ prev[i]);
    aes.encryptBlock(x, e);

    uint8_t* lastRegion = out.data() + (q - 1) * 16;
    const uint8_t* partial = plaintext.data() + q * 16;
    for (size_t i = 0; i < r; ++i) lastRegion[i] = static_cast<uint8_t>(partial[i] ^ e[i]);
    for (size_t i = r; i < 16; ++i) lastRegion[i] = e[i];
    for (size_t i = 0; i < r; ++i) out[q * 16 + i] = e[i];
    return out;
}

Bytes aes128CbcCtsDecrypt(const Bytes& key, const Bytes& iv, const Bytes& ciphertext) {
    requireBlockSized(key, iv);
    const size_t n = ciphertext.size();
    if (n == 0) return {};
    if (n % 16 == 0) {
        Bytes out(n);
        Aes128 aes(key);
        aes128CbcDecryptBlocks(aes, iv.data(), ciphertext.data(), n, out.data());
        return out;
    }
    if (n < 16) throwError(ErrorCode::PayloadTooShort, "CTS requires at least one AES block");

    Aes128 aes(key);
    const size_t r = n % 16;
    const size_t q = n / 16;
    const size_t prefixLen = (q - 1) * 16;

    Bytes out(n);
    if (prefixLen > 0) {
        aes128CbcDecryptBlocks(aes, iv.data(), ciphertext.data(), prefixLen, out.data());
    }

    const uint8_t* finalTail = ciphertext.data() + q * 16;
    const uint8_t* lastRegion = ciphertext.data() + (q - 1) * 16;
    uint8_t e[16];
    for (size_t i = 0; i < r; ++i) e[i] = finalTail[i];
    for (size_t i = r; i < 16; ++i) e[i] = lastRegion[i];

    const uint8_t* prev = (q == 1) ? iv.data() : ciphertext.data() + (q - 2) * 16;
    uint8_t pLast[16];
    aes.decryptBlock(e, pLast);
    for (int i = 0; i < 16; ++i) {
        pLast[i] = static_cast<uint8_t>(pLast[i] ^ prev[i]);
        out[(q - 1) * 16 + i] = pLast[i];
    }
    for (size_t i = 0; i < r; ++i) {
        out[q * 16 + i] = static_cast<uint8_t>(lastRegion[i] ^ e[i]);
    }
    return out;
}

} // namespace bissca
