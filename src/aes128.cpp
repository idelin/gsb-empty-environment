#include "bacnet/clause24/aes128.hpp"

#include <cstring>

namespace bacnet::clause24 {

namespace {

constexpr Byte kSBox[256] = {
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

constexpr Byte kInvSBox[256] = {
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

constexpr Byte kRcon[11] = {0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};

inline Byte xtime(Byte value) {
    return static_cast<Byte>(static_cast<unsigned>(value << 1) ^
                             ((value & 0x80u) != 0 ? 0x1Bu : 0x00u));
}

Byte gfMultiply(Byte a, Byte b) {
    unsigned aa = a;
    unsigned bb = b;
    unsigned result = 0;
    for (unsigned i = 0; i < 8; ++i) {
        if ((bb & 1u) != 0) result ^= aa;
        unsigned high = aa & 0x80u;
        aa = (aa << 1) & 0xFFu;
        if (high != 0) aa ^= 0x1Bu;
        bb >>= 1;
    }
    return static_cast<Byte>(result & 0xFFu);
}

void addRoundKey(Byte state[16], const std::uint32_t roundKey[4]) {
    for (unsigned column = 0; column < 4; ++column) {
        for (unsigned row = 0; row < 4; ++row) {
            unsigned shift = 24u - 8u * row;
            state[row + 4 * column] ^=
                static_cast<Byte>((roundKey[column] >> shift) & 0xFFu);
        }
    }
}

void subBytes(Byte state[16], const Byte sBox[256]) {
    for (unsigned i = 0; i < 16; ++i) state[i] = sBox[state[i]];
}

void shiftRows(Byte state[16]) {
    Byte temp[16];
    std::memcpy(temp, state, sizeof(temp));
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned column = 0; column < 4; ++column) {
            state[row + 4 * column] = temp[row + 4 * ((column + row) % 4)];
        }
    }
}

void invShiftRows(Byte state[16]) {
    Byte temp[16];
    std::memcpy(temp, state, sizeof(temp));
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned column = 0; column < 4; ++column) {
            state[row + 4 * column] = temp[row + 4 * ((column + 4u - row) % 4)];
        }
    }
}

void mixColumns(Byte state[16]) {
    for (unsigned column = 0; column < 4; ++column) {
        Byte* s = state + 4 * column;
        Byte a0 = s[0];
        Byte a1 = s[1];
        Byte a2 = s[2];
        Byte a3 = s[3];
        s[0] = static_cast<Byte>(xtime(a0) ^ gfMultiply(a1, 0x03) ^ a2 ^ a3);
        s[1] = static_cast<Byte>(a0 ^ xtime(a1) ^ gfMultiply(a2, 0x03) ^ a3);
        s[2] = static_cast<Byte>(a0 ^ a1 ^ xtime(a2) ^ gfMultiply(a3, 0x03));
        s[3] = static_cast<Byte>(gfMultiply(a0, 0x03) ^ a1 ^ a2 ^ xtime(a3));
    }
}

void invMixColumns(Byte state[16]) {
    for (unsigned column = 0; column < 4; ++column) {
        Byte* s = state + 4 * column;
        Byte a0 = s[0];
        Byte a1 = s[1];
        Byte a2 = s[2];
        Byte a3 = s[3];
        s[0] = static_cast<Byte>(gfMultiply(a0, 0x0E) ^ gfMultiply(a1, 0x0B) ^
                                 gfMultiply(a2, 0x0D) ^ gfMultiply(a3, 0x09));
        s[1] = static_cast<Byte>(gfMultiply(a0, 0x09) ^ gfMultiply(a1, 0x0E) ^
                                 gfMultiply(a2, 0x0B) ^ gfMultiply(a3, 0x0D));
        s[2] = static_cast<Byte>(gfMultiply(a0, 0x0D) ^ gfMultiply(a1, 0x09) ^
                                 gfMultiply(a2, 0x0E) ^ gfMultiply(a3, 0x0B));
        s[3] = static_cast<Byte>(gfMultiply(a0, 0x0B) ^ gfMultiply(a1, 0x0D) ^
                                 gfMultiply(a2, 0x09) ^ gfMultiply(a3, 0x0E));
    }
}

} // namespace

Aes128::Aes128(const std::array<Byte, kAes128KeyLength>& key) {
    std::uint32_t words[44];
    for (unsigned i = 0; i < 4; ++i) {
        words[i] = getU32BE(key.data() + 4 * i);
    }
    for (unsigned i = 4; i < 44; ++i) {
        std::uint32_t temp = words[i - 1];
        if (i % 4 == 0) {
            temp = (temp << 8) | (temp >> 24); // RotWord
            temp = (static_cast<std::uint32_t>(kSBox[(temp >> 24) & 0xFFu]) << 24) |
                   (static_cast<std::uint32_t>(kSBox[(temp >> 16) & 0xFFu]) << 16) |
                   (static_cast<std::uint32_t>(kSBox[(temp >> 8) & 0xFFu]) << 8) |
                   static_cast<std::uint32_t>(kSBox[temp & 0xFFu]);
            temp ^= static_cast<std::uint32_t>(kRcon[i / 4]) << 24;
        }
        words[i] = words[i - 4] ^ temp;
    }
    std::memcpy(roundKeys_.data(), words, sizeof(words));
}

void Aes128::encryptBlock(const Byte input[kAesBlockSize], Byte output[kAesBlockSize]) const {
    Byte state[16];
    std::memcpy(state, input, 16);

    addRoundKey(state, roundKeys_.data());
    for (unsigned round = 1; round <= 9; ++round) {
        subBytes(state, kSBox);
        shiftRows(state);
        mixColumns(state);
        addRoundKey(state, roundKeys_.data() + 4 * round);
    }
    subBytes(state, kSBox);
    shiftRows(state);
    addRoundKey(state, roundKeys_.data() + 40);

    std::memcpy(output, state, 16);
}

void Aes128::decryptBlock(const Byte input[kAesBlockSize], Byte output[kAesBlockSize]) const {
    Byte state[16];
    std::memcpy(state, input, 16);

    addRoundKey(state, roundKeys_.data() + 40);
    for (unsigned round = 9; round >= 1; --round) {
        invShiftRows(state);
        subBytes(state, kInvSBox);
        addRoundKey(state, roundKeys_.data() + 4 * round);
        invMixColumns(state);
    }
    invShiftRows(state);
    subBytes(state, kInvSBox);
    addRoundKey(state, roundKeys_.data());

    std::memcpy(output, state, 16);
}

Bytes cbcEncryptBlocks(const Aes128& cipher, const std::array<Byte, kAesBlockSize>& iv,
                       ByteView blocks) {
    Bytes output(blocks.size());
    Byte previous[16];
    std::memcpy(previous, iv.data(), 16);

    for (std::size_t offset = 0; offset + 16 <= blocks.size(); offset += 16) {
        Byte block[16];
        for (unsigned i = 0; i < 16; ++i) {
            block[i] = static_cast<Byte>(blocks[offset + i] ^ previous[i]);
        }
        cipher.encryptBlock(block, output.data() + offset);
        std::memcpy(previous, output.data() + offset, 16);
    }
    return output;
}

Bytes cbcDecryptBlocks(const Aes128& cipher, const std::array<Byte, kAesBlockSize>& iv,
                       ByteView blocks) {
    Bytes output(blocks.size());
    Byte previous[16];
    std::memcpy(previous, iv.data(), 16);

    for (std::size_t offset = 0; offset + 16 <= blocks.size(); offset += 16) {
        const Byte* cipherBlock = blocks.data() + offset;
        Byte plainBlock[16];
        cipher.decryptBlock(cipherBlock, plainBlock);
        for (unsigned i = 0; i < 16; ++i) {
            output[offset + i] = static_cast<Byte>(plainBlock[i] ^ previous[i]);
        }
        std::memcpy(previous, cipherBlock, 16);
    }
    return output;
}

Bytes pkcs7Pad(ByteView plaintext) {
    Byte pad = static_cast<Byte>(kAesBlockSize - (plaintext.size() % kAesBlockSize));
    Bytes padded;
    padded.reserve(plaintext.size() + pad);
    padded.insert(padded.end(), plaintext.begin(), plaintext.end());
    padded.insert(padded.end(), pad, pad);
    return padded;
}

bool validPkcs7Padding(ByteView padded) {
    if (padded.size() < kAesBlockSize || (padded.size() % kAesBlockSize) != 0) {
        return false;
    }
    const Byte pad = padded[padded.size() - 1];
    const unsigned rangeOk = (pad >= 1u && pad <= kAesBlockSize) ? 1u : 0u;

    // Accumulate mismatches over the full block.  Position i belongs to the
    // padding region only when i < pad; the mask is arithmetic so the check
    // has no secret-dependent branch or early return.
    unsigned mismatch = 0;
    for (unsigned i = 0; i < kAesBlockSize; ++i) {
        const Byte candidate = padded[padded.size() - 1 - i];
        const unsigned inPadding = (static_cast<unsigned>(i) < pad) ? 1u : 0u;
        mismatch |= inPadding & static_cast<unsigned>(candidate ^ pad);
    }
    return rangeOk != 0 && mismatch == 0;
}

bool stripPkcs7Padding(Bytes& plaintext, ByteView padded) {
    if (!validPkcs7Padding(padded)) return false;
    const Byte pad = padded[padded.size() - 1];
    plaintext.assign(padded.begin(), padded.end() - pad);
    return true;
}

Bytes aes128CbcEncrypt(const std::array<Byte, kAes128KeyLength>& key,
                       const std::array<Byte, kAesBlockSize>& iv, ByteView plaintext) {
    Aes128 cipher(key);
    Bytes padded = pkcs7Pad(plaintext);
    return cbcEncryptBlocks(cipher, iv, ByteView(padded));
}

Result<Bytes> aes128CbcDecrypt(const std::array<Byte, kAes128KeyLength>& key,
                               const std::array<Byte, kAesBlockSize>& iv,
                               ByteView ciphertext) {
    if (ciphertext.size() == 0 || (ciphertext.size() % kAesBlockSize) != 0) {
        return Error::PaddingInvalid;
    }
    Aes128 cipher(key);
    Bytes unpaddedBlock = cbcDecryptBlocks(cipher, iv, ciphertext);
    Bytes plaintext;
    if (!stripPkcs7Padding(plaintext, ByteView(unpaddedBlock))) {
        return Error::PaddingInvalid;
    }
    return Result<Bytes>(std::move(plaintext));
}

std::array<Byte, kAesBlockSize> deriveWrapperIv(
    const std::array<Byte, kAes128KeyLength>& aesKey,
    std::uint8_t keyRevision, std::uint16_t keyIdentifier,
    std::uint32_t sourceDeviceInstance, std::uint32_t messageId,
    std::uint32_t timestamp) {
    Bytes nonce;
    nonce.reserve(kAesBlockSize);
    putU8(nonce, keyRevision);
    putU16BE(nonce, keyIdentifier);
    putU32BE(nonce, sourceDeviceInstance);
    putU32BE(nonce, messageId);
    putU32BE(nonce, timestamp);
    while (nonce.size() < kAesBlockSize) nonce.push_back(0);

    Aes128 cipher(aesKey);
    std::array<Byte, kAesBlockSize> iv{};
    cipher.encryptBlock(nonce.data(), iv.data());
    return iv;
}

} // namespace bacnet::clause24
