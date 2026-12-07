#include "seos/aes.hpp"

#include <cstring>
#include <stdexcept>

namespace seos {

namespace {

// FIPS-197 正向 S-box（256 字节）。
constexpr std::uint8_t kSbox[256] = {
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
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16};

constexpr std::uint8_t kRcon[11] = {
    0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};

const std::uint8_t* inverseSbox() {
    static std::uint8_t inv[256];
    static bool initialized = false;
    if (!initialized) {
        for (int i = 0; i < 256; ++i) {
            inv[kSbox[i]] = static_cast<std::uint8_t>(i);
        }
        initialized = true;
    }
    return inv;
}

std::uint8_t xtime(std::uint8_t x) {
    return static_cast<std::uint8_t>((x << 1) ^ ((x & 0x80U) ? 0x1bU : 0x00U));
}

std::uint8_t gmul(std::uint8_t a, std::uint8_t b) {
    std::uint8_t result = 0;
    while (b != 0) {
        if ((b & 1U) != 0) result ^= a;
        a = xtime(a);
        b = static_cast<std::uint8_t>(b >> 1);
    }
    return result;
}

void addRoundKey(std::uint8_t state[16], const std::uint8_t* roundKey) {
    for (int i = 0; i < 16; ++i) state[i] ^= roundKey[i];
}

void subBytes(std::uint8_t state[16]) {
    for (int i = 0; i < 16; ++i) state[i] = kSbox[state[i]];
}

void invSubBytes(std::uint8_t state[16]) {
    const std::uint8_t* inv = inverseSbox();
    for (int i = 0; i < 16; ++i) state[i] = inv[state[i]];
}

// 状态按列主序排列：state[row + 4*column]。
void shiftRows(std::uint8_t state[16]) {
    std::uint8_t temp[16];
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            temp[row + 4 * col] = state[row + 4 * ((col + row) & 3)];
        }
    }
    std::memcpy(state, temp, sizeof(temp));
}

void invShiftRows(std::uint8_t state[16]) {
    std::uint8_t temp[16];
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            temp[row + 4 * col] = state[row + 4 * ((col - row + 4) & 3)];
        }
    }
    std::memcpy(state, temp, sizeof(temp));
}

void mixColumns(std::uint8_t state[16]) {
    for (int col = 0; col < 4; ++col) {
        std::uint8_t* a = state + 4 * col;
        std::uint8_t a0 = a[0];
        std::uint8_t a1 = a[1];
        std::uint8_t a2 = a[2];
        std::uint8_t a3 = a[3];
        a[0] = static_cast<std::uint8_t>(gmul(2, a0) ^ gmul(3, a1) ^ a2 ^ a3);
        a[1] = static_cast<std::uint8_t>(a0 ^ gmul(2, a1) ^ gmul(3, a2) ^ a3);
        a[2] = static_cast<std::uint8_t>(a0 ^ a1 ^ gmul(2, a2) ^ gmul(3, a3));
        a[3] = static_cast<std::uint8_t>(gmul(3, a0) ^ a1 ^ a2 ^ gmul(2, a3));
    }
}

void invMixColumns(std::uint8_t state[16]) {
    for (int col = 0; col < 4; ++col) {
        std::uint8_t* a = state + 4 * col;
        std::uint8_t a0 = a[0];
        std::uint8_t a1 = a[1];
        std::uint8_t a2 = a[2];
        std::uint8_t a3 = a[3];
        a[0] = static_cast<std::uint8_t>(gmul(14, a0) ^ gmul(11, a1) ^ gmul(13, a2) ^ gmul(9, a3));
        a[1] = static_cast<std::uint8_t>(gmul(9, a0) ^ gmul(14, a1) ^ gmul(11, a2) ^ gmul(13, a3));
        a[2] = static_cast<std::uint8_t>(gmul(13, a0) ^ gmul(9, a1) ^ gmul(14, a2) ^ gmul(11, a3));
        a[3] = static_cast<std::uint8_t>(gmul(11, a0) ^ gmul(13, a1) ^ gmul(9, a2) ^ gmul(14, a3));
    }
}

// CMAC 子密钥左移 128 位；最高位为 1 时异或 Rb = 0x87。
void cmacShiftSubkey(const std::uint8_t src[16], std::uint8_t dst[16]) {
    std::uint8_t overflow = static_cast<std::uint8_t>(src[0] >> 7);
    for (int i = 0; i < 15; ++i) {
        dst[i] = static_cast<std::uint8_t>((src[i] << 1) | (src[i + 1] >> 7));
    }
    dst[15] = static_cast<std::uint8_t>(src[15] << 1);
    if (overflow != 0) dst[15] ^= 0x87;
}

}  // namespace

Aes128::Aes128(const Bytes& key) {
    if (key.size() != kAes128KeySize) {
        throw std::invalid_argument("AES-128 key must be exactly 16 bytes");
    }
    expandKey(key.data());
}

Aes128::Aes128(const std::uint8_t key[kAes128KeySize]) {
    expandKey(key);
}

void Aes128::expandKey(const std::uint8_t key[kAes128KeySize]) {
    std::memcpy(roundKeys_, key, kAes128KeySize);
    std::uint8_t temp[4];
    for (int i = 4; i < 44; ++i) {
        temp[0] = roundKeys_[4 * (i - 1) + 0];
        temp[1] = roundKeys_[4 * (i - 1) + 1];
        temp[2] = roundKeys_[4 * (i - 1) + 2];
        temp[3] = roundKeys_[4 * (i - 1) + 3];
        if ((i & 3) == 0) {
            std::uint8_t rotated0 = kSbox[temp[1]];
            std::uint8_t rotated1 = kSbox[temp[2]];
            std::uint8_t rotated2 = kSbox[temp[3]];
            std::uint8_t rotated3 = kSbox[temp[0]];
            temp[0] = static_cast<std::uint8_t>(rotated0 ^ kRcon[i / 4]);
            temp[1] = rotated1;
            temp[2] = rotated2;
            temp[3] = rotated3;
        }
        for (int j = 0; j < 4; ++j) {
            roundKeys_[4 * i + j] =
                static_cast<std::uint8_t>(roundKeys_[4 * (i - 4) + j] ^ temp[j]);
        }
    }
}

void Aes128::encryptBlock(const std::uint8_t in[kAes128BlockSize],
                          std::uint8_t out[kAes128BlockSize]) const {
    std::uint8_t state[16];
    std::memcpy(state, in, sizeof(state));
    addRoundKey(state, roundKeys_);

    for (int round = 1; round <= 10; ++round) {
        subBytes(state);
        shiftRows(state);
        if (round != 10) mixColumns(state);
        addRoundKey(state, roundKeys_ + 16 * round);
    }
    std::memcpy(out, state, sizeof(state));
}

void Aes128::decryptBlock(const std::uint8_t in[kAes128BlockSize],
                          std::uint8_t out[kAes128BlockSize]) const {
    std::uint8_t state[16];
    std::memcpy(state, in, sizeof(state));
    addRoundKey(state, roundKeys_ + 16 * 10);

    // FIPS-197 标准逆序：初始加 K10；第 9..1 轮依次
    // InvShiftRows -> InvSubBytes -> AddRoundKey(K_r) -> InvMixColumns；
    // 末轮无 InvMix：InvShift -> InvSub -> AddRoundKey(K0)。
    for (int round = 9; round >= 1; --round) {
        invShiftRows(state);
        invSubBytes(state);
        addRoundKey(state, roundKeys_ + 16 * round);
        invMixColumns(state);
    }
    invShiftRows(state);
    invSubBytes(state);
    addRoundKey(state, roundKeys_);
    std::memcpy(out, state, sizeof(state));
}

Bytes aesCbcEncryptBlocks(const Aes128& aes,
                         const std::uint8_t iv[kAes128BlockSize],
                         const Bytes& alignedPlaintext) {
    if ((alignedPlaintext.size() % kAes128BlockSize) != 0) {
        throw std::invalid_argument("CBC plaintext must be block-aligned");
    }
    Bytes ciphertext(alignedPlaintext.size());
    std::uint8_t previous[16];
    std::memcpy(previous, iv, sizeof(previous));

    for (std::size_t offset = 0; offset < alignedPlaintext.size(); offset += 16) {
        std::uint8_t input[16];
        std::uint8_t output[16];
        for (int i = 0; i < 16; ++i) {
            input[i] = static_cast<std::uint8_t>(alignedPlaintext[offset + i] ^ previous[i]);
        }
        aes.encryptBlock(input, output);
        std::memcpy(ciphertext.data() + offset, output, 16);
        std::memcpy(previous, output, sizeof(output));
    }
    return ciphertext;
}

Bytes aesCbcDecryptBlocks(const Aes128& aes,
                          const std::uint8_t iv[kAes128BlockSize],
                          const Bytes& alignedCiphertext) {
    if ((alignedCiphertext.size() % kAes128BlockSize) != 0 || alignedCiphertext.empty()) {
        throw std::invalid_argument("CBC ciphertext must be a non-empty block multiple");
    }
    Bytes plaintext(alignedCiphertext.size());
    std::uint8_t previous[16];
    std::memcpy(previous, iv, sizeof(previous));

    for (std::size_t offset = 0; offset < alignedCiphertext.size(); offset += 16) {
        std::uint8_t block[16];
        std::uint8_t decrypted[16];
        std::memcpy(block, alignedCiphertext.data() + offset, 16);
        aes.decryptBlock(block, decrypted);
        for (int i = 0; i < 16; ++i) {
            plaintext[offset + i] = static_cast<std::uint8_t>(decrypted[i] ^ previous[i]);
        }
        std::memcpy(previous, block, sizeof(block));
    }
    return plaintext;
}

Bytes aesCmac(const Aes128& aes, const Bytes& message) {
    std::uint8_t zeroBlock[16] = {};
    std::uint8_t rawSubkey[16];
    aes.encryptBlock(zeroBlock, rawSubkey);

    std::uint8_t k1[16];
    cmacShiftSubkey(rawSubkey, k1);
    std::uint8_t k2[16];
    cmacShiftSubkey(k1, k2);

    const std::size_t blockCount = (message.size() + 15) / 16;  // 空消息为 0，下方按 1 块处理
    const std::size_t totalBlocks = blockCount == 0 ? 1 : blockCount;

    Bytes macInput;
    macInput.resize(16);
    std::memset(macInput.data(), 0, 16);

    for (std::size_t blockIndex = 0; blockIndex < totalBlocks; ++blockIndex) {
        std::uint8_t block[16] = {};
        std::size_t offset = blockIndex * 16;
        bool lastBlock = (blockIndex + 1 == totalBlocks);

        if (lastBlock) {
            std::size_t remaining = message.size() - offset;
            if (remaining == 16 && message.size() != 0) {
                std::memcpy(block, message.data() + offset, 16);
                for (int i = 0; i < 16; ++i) block[i] ^= k1[i];
            } else {
                std::size_t copyLength = remaining > 16 ? 16 : remaining;
                std::memcpy(block, message.data() + offset, copyLength);
                block[copyLength] = 0x80;
                for (int i = 0; i < 16; ++i) block[i] ^= k2[i];
            }
        } else {
            std::memcpy(block, message.data() + offset, 16);
        }

        std::uint8_t chained[16];
        for (int i = 0; i < 16; ++i) chained[i] = static_cast<std::uint8_t>(macInput[i] ^ block[i]);
        std::uint8_t next[16];
        aes.encryptBlock(chained, next);
        std::memcpy(macInput.data(), next, 16);
    }
    return macInput;
}

Bytes aesCmac(const Bytes& key, const Bytes& message) {
    Aes128 aes(key);
    return aesCmac(aes, message);
}

Bytes iso7816Pad(const Bytes& plaintext) {
    Bytes padded = plaintext;
    padded.push_back(0x80);
    while ((padded.size() % kAes128BlockSize) != 0) {
        padded.push_back(0x00);
    }
    return padded;
}

bool iso7816Unpad(const Bytes& padded, Bytes& plaintext) {
    if (padded.empty() || (padded.size() % kAes128BlockSize) != 0) {
        return false;
    }

    // 枚举 1..16 的候选填充长度，任何候选都必须满足：标记字节为 0x80，
    // 其后全部为 0x00。合法方案至多一个候选成立。
    std::size_t validPaddingLength = 0;
    for (std::size_t paddingLength = 1; paddingLength <= kAes128BlockSize; ++paddingLength) {
        std::size_t marker = padded.size() - paddingLength;
        bool candidateValid = (padded[marker] == 0x80);
        for (std::size_t i = marker + 1; i < padded.size(); ++i) {
            if (padded[i] != 0x00) candidateValid = false;
        }
        if (candidateValid) {
            if (validPaddingLength != 0) return false;  // 歧义填充，拒绝
            validPaddingLength = paddingLength;
        }
    }

    if (validPaddingLength == 0) return false;
    plaintext.assign(padded.begin(),
                     padded.end() - static_cast<std::ptrdiff_t>(validPaddingLength));
    return true;
}

}  // namespace seos
