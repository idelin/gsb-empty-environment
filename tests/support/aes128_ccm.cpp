#include "support/aes128_ccm.hpp"

#include <cstring>

namespace knxtest {

namespace {

constexpr Byte kSBox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b,
    0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
    0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26,
    0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2,
    0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
    0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed,
    0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f,
    0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
    0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec,
    0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14,
    0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
    0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d,
    0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f,
    0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
    0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11,
    0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f,
    0xb0, 0x54, 0xbb, 0x16};

constexpr Byte kRcon[11] = {
    0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};

Byte xtime(Byte value) {
    return static_cast<Byte>((value << 1) ^ ((value & 0x80u) ? 0x1b : 0x00));
}

void expandKey(const Aes128Key& key, Byte roundKeys[176]) {
    std::memcpy(roundKeys, key.data(), 16);
    for (int word = 4; word < 44; ++word) {
        Byte temp[4];
        std::memcpy(temp, roundKeys + 4 * (word - 1), 4);
        if (word % 4 == 0) {
            const Byte rotated = temp[0];
            temp[0] = kSBox[temp[1]];
            temp[1] = kSBox[temp[2]];
            temp[2] = kSBox[temp[3]];
            temp[3] = kSBox[rotated];
            temp[0] ^= kRcon[word / 4];
        }
        for (int byte = 0; byte < 4; ++byte) {
            roundKeys[4 * word + byte] =
                roundKeys[4 * (word - 4) + byte] ^ temp[byte];
        }
    }
}

void addRoundKey(Byte state[16], const Byte roundKey[16]) {
    for (int i = 0; i < 16; ++i) {
        state[i] ^= roundKey[i];
    }
}

void subBytes(Byte state[16]) {
    for (int i = 0; i < 16; ++i) {
        state[i] = kSBox[state[i]];
    }
}

// State is column-major: state[row + 4 * column].
void shiftRows(Byte state[16]) {
    Byte temporary;

    temporary = state[1];
    state[1] = state[5];
    state[5] = state[9];
    state[9] = state[13];
    state[13] = temporary;

    temporary = state[2];
    state[2] = state[10];
    state[10] = temporary;
    temporary = state[6];
    state[6] = state[14];
    state[14] = temporary;

    temporary = state[15];
    state[15] = state[11];
    state[11] = state[7];
    state[7] = state[3];
    state[3] = temporary;
}

void mixColumns(Byte state[16]) {
    for (int column = 0; column < 4; ++column) {
        Byte* columnPointer = state + 4 * column;
        const Byte a0 = columnPointer[0];
        const Byte a1 = columnPointer[1];
        const Byte a2 = columnPointer[2];
        const Byte a3 = columnPointer[3];
        const Byte xorAll = static_cast<Byte>(a0 ^ a1 ^ a2 ^ a3);

        columnPointer[0] = static_cast<Byte>(
            a0 ^ xorAll ^ xtime(static_cast<Byte>(a0 ^ a1)));
        columnPointer[1] = static_cast<Byte>(
            a1 ^ xorAll ^ xtime(static_cast<Byte>(a1 ^ a2)));
        columnPointer[2] = static_cast<Byte>(
            a2 ^ xorAll ^ xtime(static_cast<Byte>(a2 ^ a3)));
        columnPointer[3] = static_cast<Byte>(
            a3 ^ xorAll ^ xtime(static_cast<Byte>(a3 ^ a0)));
    }
}

AesBlock aesEncryptBlockWithRoundKeys(const Byte roundKeys[176],
                                       const AesBlock& block) {
    Byte state[16];
    std::memcpy(state, block.data(), 16);

    addRoundKey(state, roundKeys);
    for (int round = 1; round < 10; ++round) {
        subBytes(state);
        shiftRows(state);
        mixColumns(state);
        addRoundKey(state, roundKeys + 16 * round);
    }
    subBytes(state);
    shiftRows(state);
    addRoundKey(state, roundKeys + 160);

    AesBlock output{};
    std::memcpy(output.data(), state, 16);
    return output;
}

// Build a CCM counter/block Bx. flags already contains the CCM flag bits;
// the low L bits encoding L-1 are added by the caller via flags.
AesBlock buildCcmBlock(Byte flags, ByteView nonce, std::size_t lengthFieldSize,
                       std::uint64_t lengthValue) {
    AesBlock block{};
    block[0] = flags;
    std::memcpy(block.data() + 1, nonce.data(), nonce.size());
    for (std::size_t i = 0; i < lengthFieldSize; ++i) {
        block[16 - lengthFieldSize + i] =
            static_cast<Byte>((lengthValue >> (8 * (lengthFieldSize - 1 - i))) &
                              0xFFu);
    }
    return block;
}

// RFC 3610 A-data formatting: length prefix followed by the AAD, zero-padded
// to a multiple of 16.
ByteVector formatAssociatedData(ByteView aad) {
    ByteVector formatted;
    const std::size_t aadLength = aad.size();

    if (aadLength < 0xFF00u) {
        formatted.push_back(static_cast<Byte>((aadLength >> 8) & 0xFFu));
        formatted.push_back(static_cast<Byte>(aadLength & 0xFFu));
    } else if (aadLength <= 0xFFFFFFFFu) {
        formatted.push_back(0xFF);
        formatted.push_back(0xFE);
        for (int i = 3; i >= 0; --i) {
            formatted.push_back(
                static_cast<Byte>((aadLength >> (8 * i)) & 0xFFu));
        }
    } else {
        formatted.push_back(0xFF);
        formatted.push_back(0xFF);
        for (int i = 7; i >= 0; --i) {
            formatted.push_back(
                static_cast<Byte>((aadLength >> (8 * i)) & 0xFFu));
        }
    }

    formatted.insert(formatted.end(), aad.data(), aad.data() + aad.size());
    while (formatted.size() % 16 != 0) {
        formatted.push_back(0x00);
    }
    return formatted;
}

ByteVector padPlaintext(ByteView plaintext) {
    ByteVector padded(plaintext.data(), plaintext.data() + plaintext.size());
    while (padded.size() % 16 != 0) {
        padded.push_back(0x00);
    }
    return padded;
}

// Compute the raw CBC-MAC (16 bytes) over B0 || formatted AAD || padded P.
AesBlock computeCbcMac(const Byte roundKeys[176], const AesBlock& b0,
                       ByteView aad, ByteView plaintext) {
    ByteVector macInput;
    macInput.insert(macInput.end(), b0.begin(), b0.end());
    ByteVector formattedAad = formatAssociatedData(aad);
    macInput.insert(macInput.end(), formattedAad.begin(), formattedAad.end());
    ByteVector paddedPlaintext = padPlaintext(plaintext);
    macInput.insert(macInput.end(), paddedPlaintext.begin(),
                    paddedPlaintext.end());

    AesBlock chaining = aesEncryptBlockWithRoundKeys(roundKeys, b0);
    for (std::size_t offset = 16; offset < macInput.size(); offset += 16) {
        AesBlock block{};
        for (int i = 0; i < 16; ++i) {
            block[i] = chaining[i] ^ macInput[offset + i];
        }
        chaining = aesEncryptBlockWithRoundKeys(roundKeys, block);
    }
    return chaining;
}

ByteVector ctrKeystream(const Byte roundKeys[176],
                        ByteView nonce, std::size_t lengthFieldSize,
                        std::size_t payloadLength) {
    ByteVector keystream;
    std::size_t counter = 1;  // payload encryption uses A_1, A_2, ...
    while (keystream.size() < payloadLength) {
        AesBlock counterBlock = buildCcmBlock(
            static_cast<Byte>(lengthFieldSize - 1), nonce, lengthFieldSize,
            counter);
        AesBlock streamBlock =
            aesEncryptBlockWithRoundKeys(roundKeys, counterBlock);
        keystream.insert(keystream.end(), streamBlock.begin(),
                         streamBlock.end());
        ++counter;
    }
    keystream.resize(payloadLength);
    return keystream;
}

}  // namespace

AesBlock aes128EncryptBlock(const Aes128Key& key, const AesBlock& block) {
    Byte roundKeys[176];
    expandKey(key, roundKeys);
    return aesEncryptBlockWithRoundKeys(roundKeys, block);
}

CcmSealed ccmEncrypt(const Aes128Key& key, ByteView nonce, ByteView associatedData,
                     ByteView plaintext, std::size_t macLength) {
    CcmSealed sealed;
    sealed.mac.assign(macLength, 0x00);

    const std::size_t nonceLength = nonce.size();
    const std::size_t lengthFieldSize = 15 - nonceLength;  // L
    const Byte flags = static_cast<Byte>(
        (associatedData.empty() ? 0x00 : 0x40) |
        (((macLength - 2) / 2) << 3) | (lengthFieldSize - 1));

    Byte roundKeys[176];
    expandKey(key, roundKeys);

    const AesBlock b0 = buildCcmBlock(flags, nonce, lengthFieldSize,
                                      plaintext.size());
    const AesBlock rawMac = computeCbcMac(roundKeys, b0, associatedData,
                                         plaintext);

    // The authentication tag is rawMac XOR AES(A_0), where A_0 is the
    // counter block with counter zero.
    const AesBlock a0 = buildCcmBlock(
        static_cast<Byte>(lengthFieldSize - 1), nonce, lengthFieldSize, 0);
    const AesBlock tagMask =
        aesEncryptBlockWithRoundKeys(roundKeys, a0);
    for (std::size_t i = 0; i < macLength; ++i) {
        sealed.mac[i] = static_cast<Byte>(rawMac[i] ^ tagMask[i]);
    }

    const ByteVector keystream = ctrKeystream(
        roundKeys, nonce, lengthFieldSize, plaintext.size());
    sealed.ciphertext.resize(plaintext.size());
    for (std::size_t i = 0; i < plaintext.size(); ++i) {
        sealed.ciphertext[i] = static_cast<Byte>(plaintext[i] ^ keystream[i]);
    }
    return sealed;
}

std::optional<ByteVector> ccmVerifyDecrypt(
    const Aes128Key& key, ByteView nonce, ByteView associatedData,
    ByteView ciphertext, ByteView mac, std::size_t macLength) {
    if (mac.size() != macLength || macLength < 4 || macLength > 16 ||
        (macLength % 2) != 0) {
        return std::nullopt;
    }
    const std::size_t nonceLength = nonce.size();
    if (nonceLength < 7 || nonceLength > 14) {
        return std::nullopt;
    }
    const std::size_t lengthFieldSize = 15 - nonceLength;

    Byte roundKeys[176];
    expandKey(key, roundKeys);

    // Decrypt the payload first (CCM authenticates the plaintext).
    const ByteVector keystream = ctrKeystream(
        roundKeys, nonce, lengthFieldSize, ciphertext.size());
    ByteVector plaintext(ciphertext.size());
    for (std::size_t i = 0; i < ciphertext.size(); ++i) {
        plaintext[i] = static_cast<Byte>(ciphertext[i] ^ keystream[i]);
    }

    const Byte flags = static_cast<Byte>(
        (associatedData.empty() ? 0x00 : 0x40) |
        (((macLength - 2) / 2) << 3) | (lengthFieldSize - 1));
    const AesBlock b0 = buildCcmBlock(flags, nonce, lengthFieldSize,
                                      plaintext.size());
    const AesBlock rawMac =
        computeCbcMac(roundKeys, b0, associatedData, ByteView(plaintext));

    const AesBlock a0 = buildCcmBlock(
        static_cast<Byte>(lengthFieldSize - 1), nonce, lengthFieldSize, 0);
    const AesBlock tagMask =
        aesEncryptBlockWithRoundKeys(roundKeys, a0);

    // Constant-time tag comparison.
    Byte difference = 0;
    for (std::size_t i = 0; i < macLength; ++i) {
        difference |= static_cast<Byte>(mac[i] ^
                                        static_cast<Byte>(rawMac[i] ^ tagMask[i]));
    }
    if (difference != 0) {
        return std::nullopt;
    }
    return plaintext;
}

knxfw::CcmVerifyDecryptCallback makeCcmCallback(const Aes128Key& key) {
    return [key](const knxfw::CcmVerificationRequest& request,
                 knxfw::ByteVector& plaintext) -> bool {
        std::optional<ByteVector> decoded = ccmVerifyDecrypt(
            key, request.nonce, request.associatedData, request.ciphertext,
            request.mac, knxfw::kCcmMacSize);
        if (!decoded.has_value()) {
            return false;
        }
        plaintext = std::move(*decoded);
        return true;
    };
}

}  // namespace knxtest
