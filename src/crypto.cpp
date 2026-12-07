#include "calypso/crypto.hpp"

#include <algorithm>
#include <chrono>
#include <random>
#include <stdexcept>

namespace calypso {

namespace {

constexpr Byte kSbox[256] = {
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

constexpr Byte kInverseSbox[256] = {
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

constexpr Byte kRoundConstants[10] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};

Byte xtime(Byte value) {
    return static_cast<Byte>((static_cast<unsigned>(value) << 1) ^ ((value & 0x80) ? 0x1b : 0x00));
}

Byte gfMultiply(Byte left, Byte right) {
    Byte result = 0;
    for (int bit = 0; bit < 8; ++bit) {
        if (right & 0x01) result ^= left;
        const Byte high_bit = static_cast<Byte>(left & 0x80);
        left = static_cast<Byte>(left << 1);
        if (high_bit) left ^= 0x1B;
        right = static_cast<Byte>(right >> 1);
    }
    return result;
}

void addRoundKey(AesBlock& state, const Byte* round_key) {
    for (std::size_t i = 0; i < 16; ++i) state[i] ^= round_key[i];
}

void subBytes(AesBlock& state, const Byte* sbox) {
    for (Byte& value : state) value = sbox[value];
}

void shiftRows(AesBlock& state) {
    AesBlock original = state;
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            state[static_cast<std::size_t>(row + 4 * col)] =
                original[static_cast<std::size_t>(row + 4 * ((col + row) % 4))];
        }
    }
}

void inverseShiftRows(AesBlock& state) {
    AesBlock original = state;
    for (int row = 0; row < 4; ++row) {
        for (int col = 0; col < 4; ++col) {
            state[static_cast<std::size_t>(row + 4 * col)] =
                original[static_cast<std::size_t>(row + 4 * ((col - row + 4) % 4))];
        }
    }
}

void mixColumns(AesBlock& state) {
    for (int col = 0; col < 4; ++col) {
        Byte* column = state.data() + 4 * col;
        const Byte a0 = column[0];
        const Byte a1 = column[1];
        const Byte a2 = column[2];
        const Byte a3 = column[3];
        const Byte x = static_cast<Byte>(a0 ^ a1 ^ a2 ^ a3);
        column[0] = static_cast<Byte>(xtime(a0) ^ (xtime(a1) ^ a1) ^ a2 ^ a3);
        column[1] = static_cast<Byte>(a0 ^ xtime(a1) ^ (xtime(a2) ^ a2) ^ a3);
        column[2] = static_cast<Byte>(a0 ^ a1 ^ xtime(a2) ^ (xtime(a3) ^ a3));
        column[3] = static_cast<Byte>((xtime(a0) ^ a0) ^ a1 ^ a2 ^ xtime(a3));
        (void)x;
    }
}

void inverseMixColumns(AesBlock& state) {
    for (int col = 0; col < 4; ++col) {
        Byte* column = state.data() + 4 * col;
        const Byte a0 = column[0];
        const Byte a1 = column[1];
        const Byte a2 = column[2];
        const Byte a3 = column[3];
        column[0] = static_cast<Byte>(gfMultiply(a0, 0x0E) ^ gfMultiply(a1, 0x0B) ^
                                      gfMultiply(a2, 0x0D) ^ gfMultiply(a3, 0x09));
        column[1] = static_cast<Byte>(gfMultiply(a0, 0x09) ^ gfMultiply(a1, 0x0E) ^
                                      gfMultiply(a2, 0x0B) ^ gfMultiply(a3, 0x0D));
        column[2] = static_cast<Byte>(gfMultiply(a0, 0x0D) ^ gfMultiply(a1, 0x09) ^
                                      gfMultiply(a2, 0x0E) ^ gfMultiply(a3, 0x0B));
        column[3] = static_cast<Byte>(gfMultiply(a0, 0x0B) ^ gfMultiply(a1, 0x0D) ^
                                      gfMultiply(a2, 0x09) ^ gfMultiply(a3, 0x0E));
    }
}

Bytes leftShift128(AesBlock value) {
    Byte carry = 0;
    for (int i = 15; i >= 0; --i) {
        const Byte highest = static_cast<Byte>(value[i] & 0x80);
        value[i] = static_cast<Byte>((value[i] << 1) | carry);
        carry = static_cast<Byte>(highest >> 7);
    }
    return Bytes(value.begin(), value.end());
}

}  // namespace

Aes128::Aes128(const Key16& key) {
    for (std::size_t i = 0; i < 16; ++i) round_keys_[i] = key[i];

    for (int word = 4; word < 44; ++word) {
        Byte temp[4] = {round_keys_[static_cast<std::size_t>((word - 1) * 4)],
                         round_keys_[static_cast<std::size_t>((word - 1) * 4 + 1)],
                         round_keys_[static_cast<std::size_t>((word - 1) * 4 + 2)],
                         round_keys_[static_cast<std::size_t>((word - 1) * 4 + 3)]};

        if (word % 4 == 0) {
            const Byte rotated[4] = {temp[1], temp[2], temp[3], temp[0]};
            for (int i = 0; i < 4; ++i) temp[i] = kSbox[rotated[i]];
            temp[0] ^= kRoundConstants[word / 4 - 1];
        }

        const std::size_t target = static_cast<std::size_t>(word * 4);
        const std::size_t source = static_cast<std::size_t>((word - 4) * 4);
        for (int i = 0; i < 4; ++i) {
            round_keys_[target + i] = round_keys_[source + i] ^ temp[i];
        }
    }
}

AesBlock Aes128::encryptBlock(const AesBlock& block) const {
    AesBlock state = block;
    addRoundKey(state, round_keys_.data());

    for (int round = 1; round <= 9; ++round) {
        subBytes(state, kSbox);
        shiftRows(state);
        mixColumns(state);
        addRoundKey(state, round_keys_.data() + static_cast<std::size_t>(round * 16));
    }

    subBytes(state, kSbox);
    shiftRows(state);
    addRoundKey(state, round_keys_.data() + 160);
    return state;
}

AesBlock Aes128::decryptBlock(const AesBlock& block) const {
    AesBlock state = block;
    addRoundKey(state, round_keys_.data() + 160);

    for (int round = 9; round >= 1; --round) {
        inverseShiftRows(state);
        subBytes(state, kInverseSbox);
        addRoundKey(state, round_keys_.data() + static_cast<std::size_t>(round * 16));
        inverseMixColumns(state);
    }

    inverseShiftRows(state);
    subBytes(state, kInverseSbox);
    addRoundKey(state, round_keys_.data());
    return state;
}

Bytes padIso7816Zero80(const Bytes& plaintext) {
    return padIso7816Zero80(plaintext.data(), plaintext.size());
}

Bytes padIso7816Zero80(const Byte* data, std::size_t size) {
    Bytes padded;
    padded.reserve(((size + 17) / 16) * 16);
    padded.insert(padded.end(), data, data + size);
    padded.push_back(0x80);
    while (padded.size() % 16 != 0) padded.push_back(0x00);
    return padded;
}

Bytes unpadIso7816Zero80(const Bytes& padded) {
    if (padded.size() < 1 || padded.size() % 16 != 0) {
        throw CalypsoError(ErrorCode::InvalidPadding, "ISO 7816 0x80 padding has invalid length");
    }
    std::size_t marker = padded.size() - 1;
    while (marker > 0 && padded[marker] == 0x00) --marker;
    if (padded[marker] != 0x80) {
        throw CalypsoError(ErrorCode::InvalidPadding, "ISO 7816 0x80 padding marker is missing");
    }
    return Bytes(padded.begin(), padded.begin() + static_cast<std::ptrdiff_t>(marker));
}

Bytes aesCbcEncrypt(const Key16& key, const AesBlock& iv, const Bytes& plaintext,
                    bool apply_padding) {
    if (iv.size() != 16) throw CalypsoError(ErrorCode::CryptoError, "CBC IV must be 16 bytes");
    const Bytes input = apply_padding ? padIso7816Zero80(plaintext) : plaintext;
    if (input.empty() || input.size() % 16 != 0) {
        throw CalypsoError(ErrorCode::CryptoError, "CBC plaintext must be a multiple of 16 bytes");
    }

    Aes128 cipher(key);
    Bytes output;
    output.reserve(input.size());
    AesBlock previous = iv;
    for (std::size_t offset = 0; offset < input.size(); offset += 16) {
        AesBlock block{};
        for (int i = 0; i < 16; ++i) block[i] = static_cast<Byte>(input[offset + i] ^ previous[i]);
        AesBlock encrypted = cipher.encryptBlock(block);
        output.insert(output.end(), encrypted.begin(), encrypted.end());
        previous = encrypted;
    }
    return output;
}

Bytes aesCbcDecrypt(const Key16& key, const AesBlock& iv, const Bytes& ciphertext,
                    bool remove_padding) {
    if (iv.size() != 16) throw CalypsoError(ErrorCode::CryptoError, "CBC IV must be 16 bytes");
    if (ciphertext.empty() || ciphertext.size() % 16 != 0) {
        throw CalypsoError(ErrorCode::CryptoError, "CBC ciphertext must be a multiple of 16 bytes");
    }

    Aes128 cipher(key);
    Bytes plaintext;
    plaintext.reserve(ciphertext.size());
    AesBlock previous = iv;
    for (std::size_t offset = 0; offset < ciphertext.size(); offset += 16) {
        AesBlock cipher_block{};
        for (int i = 0; i < 16; ++i) cipher_block[i] = ciphertext[offset + i];
        AesBlock decrypted = cipher.decryptBlock(cipher_block);
        for (int i = 0; i < 16; ++i) plaintext.push_back(static_cast<Byte>(decrypted[i] ^ previous[i]));
        previous = cipher_block;
    }
    return remove_padding ? unpadIso7816Zero80(plaintext) : plaintext;
}

AesCmac::AesCmac(const Key16& key) : cipher_(key) {
    deriveSubkeys();
}

void AesCmac::deriveSubkeys() {
    const AesBlock zero{};
    AesBlock left = cipher_.encryptBlock(zero);
    Bytes shifted = leftShift128(left);
    subkey1_ = AesBlock{};
    std::copy(shifted.begin(), shifted.end(), subkey1_.begin());
    if (left[0] & 0x80) subkey1_[15] ^= 0x87;

    Bytes shifted2 = leftShift128(subkey1_);
    subkey2_ = AesBlock{};
    std::copy(shifted2.begin(), shifted2.end(), subkey2_.begin());
    if (subkey1_[0] & 0x80) subkey2_[15] ^= 0x87;
}

void AesCmac::processBlock(const AesBlock& block) {
    for (std::size_t i = 0; i < 16; ++i) chaining_[i] ^= block[i];
    chaining_ = cipher_.encryptBlock(chaining_);
}

void AesCmac::update(const Byte* data, std::size_t size) {
    if (finalized_) throw CalypsoError(ErrorCode::CryptoError, "CMAC is already finalized");
    if (data == nullptr && size != 0) throw CalypsoError(ErrorCode::InvalidArgument, "null CMAC input");
    total_length_ += size;
    pending_.insert(pending_.end(), data, data + size);

    while (pending_.size() > 16) {
        AesBlock block{};
        std::copy_n(pending_.begin(), 16, block.begin());
        processBlock(block);
        pending_.erase(pending_.begin(), pending_.begin() + 16);
    }
}

void AesCmac::update(const Bytes& data) {
    update(data.data(), data.size());
}

Key16 AesCmac::finalize() {
    if (finalized_) throw CalypsoError(ErrorCode::CryptoError, "CMAC is already finalized");
    AesBlock last{};
    if (pending_.size() == 16) {
        std::copy(pending_.begin(), pending_.end(), last.begin());
        for (std::size_t i = 0; i < 16; ++i) last[i] ^= subkey1_[i];
    } else {
        std::copy(pending_.begin(), pending_.end(), last.begin());
        if (!pending_.empty()) last[pending_.size()] = 0x80;
        else last[0] = 0x80;
        for (std::size_t i = 0; i < 16; ++i) last[i] ^= subkey2_[i];
    }
    processBlock(last);
    finalized_ = true;
    secureWipe(pending_);
    return chaining_;
}

Key16 AesCmac::mac(const Key16& key, const Bytes& message) {
    return mac(key, message.data(), message.size());
}

Key16 AesCmac::mac(const Key16& key, const Byte* data, std::size_t size) {
    AesCmac cmac(key);
    cmac.update(data, size);
    return cmac.finalize();
}

Key16 aesCmac(const Key16& key, const Bytes& message) {
    return AesCmac::mac(key, message);
}

Key16 aesCmac(const Key16& key, const Byte* data, std::size_t size) {
    return AesCmac::mac(key, data, size);
}

Bytes randomBytes(std::size_t length) {
    Bytes result(length);
    std::random_device device;
    std::mt19937_64 generator(static_cast<std::uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count()) ^
        static_cast<std::uint64_t>(device()));
    for (std::size_t i = 0; i < length; ++i) {
        result[i] = static_cast<Byte>(generator() & 0xFF);
    }
    return result;
}

}  // namespace calypso
