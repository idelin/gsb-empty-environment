#ifndef BITLOCKER_TEST_CRYPTO_HPP
#define BITLOCKER_TEST_CRYPTO_HPP

#include <bitlocker/bitlocker.hpp>

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace testcrypto {

inline std::uint32_t rotr32(std::uint32_t value, unsigned bits) {
    return (value >> bits) | (value << (32 - bits));
}

inline void sha256(const std::uint8_t* data, std::size_t length,
                   std::uint8_t digest[32]) {
    static const std::uint32_t kK[64] = {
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

    std::uint32_t state[8] = {
        0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
        0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};

    std::uint8_t block[64];
    std::size_t block_length = 0;
    std::uint64_t total_bits = 0;

    auto transform = [&](const std::uint8_t* current) {
        std::uint32_t w[64];
        for (std::size_t i = 0; i < 16; ++i) {
            w[i] = (static_cast<std::uint32_t>(current[i * 4]) << 24) |
                   (static_cast<std::uint32_t>(current[i * 4 + 1]) << 16) |
                   (static_cast<std::uint32_t>(current[i * 4 + 2]) << 8) |
                   static_cast<std::uint32_t>(current[i * 4 + 3]);
        }
        for (std::size_t i = 16; i < 64; ++i) {
            const std::uint32_t s0 =
                rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 =
                rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        std::uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
        std::uint32_t e = state[4], f = state[5], g = state[6], h = state[7];

        for (std::size_t i = 0; i < 64; ++i) {
            const std::uint32_t s1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = h + s1 + ch + kK[i] + w[i];
            const std::uint32_t s0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = s0 + maj;
            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }

        state[0] += a; state[1] += b; state[2] += c; state[3] += d;
        state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    };

    for (std::size_t i = 0; i < length; ++i) {
        block[block_length++] = data[i];
        if (block_length == 64) {
            transform(block);
            total_bits += 512;
            block_length = 0;
        }
    }

    total_bits += static_cast<std::uint64_t>(length) * 8U;
    block[block_length++] = 0x80U;
    if (block_length > 56) {
        while (block_length < 64) block[block_length++] = 0;
        transform(block);
        block_length = 0;
    }
    while (block_length < 56) block[block_length++] = 0;
    for (int i = 7; i >= 0; --i) {
        block[block_length++] =
            static_cast<std::uint8_t>((total_bits >> (8 * i)) & 0xFFU);
    }
    transform(block);

    for (std::size_t i = 0; i < 8; ++i) {
        digest[i * 4] = static_cast<std::uint8_t>((state[i] >> 24) & 0xFFU);
        digest[i * 4 + 1] = static_cast<std::uint8_t>((state[i] >> 16) & 0xFFU);
        digest[i * 4 + 2] = static_cast<std::uint8_t>((state[i] >> 8) & 0xFFU);
        digest[i * 4 + 3] = static_cast<std::uint8_t>(state[i] & 0xFFU);
    }
}

inline bitlocker::Sha256Callback sha256Callback() {
    return [](bitlocker::ByteView input,
              std::array<std::uint8_t, bitlocker::kSha256Size>& digest) {
        sha256(input.data, input.size, digest.data());
        return true;
    };
}

class AesEcb {
public:
    explicit AesEcb(const std::vector<std::uint8_t>& key) {
        const std::size_t key_bytes = key.size();
        const std::size_t nk = key_bytes / 4;
        rounds_ = nk + 6;
        std::uint32_t words[60]{};
        for (std::size_t i = 0; i < nk; ++i) {
            words[i] = (static_cast<std::uint32_t>(key[i * 4]) << 24) |
                       (static_cast<std::uint32_t>(key[i * 4 + 1]) << 16) |
                       (static_cast<std::uint32_t>(key[i * 4 + 2]) << 8) |
                       static_cast<std::uint32_t>(key[i * 4 + 3]);
        }

        static const std::uint8_t rcon[11] = {
            0x00, 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1b, 0x36};

        for (std::size_t i = nk; i < 4 * (rounds_ + 1); ++i) {
            std::uint32_t temp = words[i - 1];
            if (i % nk == 0) {
                temp = static_cast<std::uint32_t>((temp << 8) | (temp >> 24));
                temp = (static_cast<std::uint32_t>(kSbox[(temp >> 24) & 0xFF]) << 24) |
                       (static_cast<std::uint32_t>(kSbox[(temp >> 16) & 0xFF]) << 16) |
                       (static_cast<std::uint32_t>(kSbox[(temp >> 8) & 0xFF]) << 8) |
                       static_cast<std::uint32_t>(kSbox[temp & 0xFF]);
                temp ^= static_cast<std::uint32_t>(rcon[i / nk]) << 24;
            } else if (nk > 6 && i % nk == 4) {
                temp = (static_cast<std::uint32_t>(kSbox[(temp >> 24) & 0xFF]) << 24) |
                       (static_cast<std::uint32_t>(kSbox[(temp >> 16) & 0xFF]) << 16) |
                       (static_cast<std::uint32_t>(kSbox[(temp >> 8) & 0xFF]) << 8) |
                       static_cast<std::uint32_t>(kSbox[temp & 0xFF]);
            }
            words[i] = words[i - nk] ^ temp;
        }

        round_keys_.resize(16 * (rounds_ + 1));
        for (std::size_t i = 0; i < 4 * (rounds_ + 1); ++i) {
            round_keys_[i * 4] = static_cast<std::uint8_t>((words[i] >> 24) & 0xFF);
            round_keys_[i * 4 + 1] = static_cast<std::uint8_t>((words[i] >> 16) & 0xFF);
            round_keys_[i * 4 + 2] = static_cast<std::uint8_t>((words[i] >> 8) & 0xFF);
            round_keys_[i * 4 + 3] = static_cast<std::uint8_t>(words[i] & 0xFF);
        }
    }

    void encryptBlock(const std::uint8_t input[16], std::uint8_t output[16]) const {
        std::uint8_t state[16];
        std::memcpy(state, input, 16);
        addRoundKey(state, 0);
        for (std::size_t round = 1; round < rounds_; ++round) {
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
    static constexpr std::uint8_t kSbox[256] = {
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

    std::size_t rounds_ = 10;
    std::vector<std::uint8_t> round_keys_;

    void addRoundKey(std::uint8_t state[16], std::size_t round) const {
        for (std::size_t i = 0; i < 16; ++i) {
            state[i] ^= round_keys_[round * 16 + i];
        }
    }

    static void subBytes(std::uint8_t state[16]) {
        for (std::size_t i = 0; i < 16; ++i) {
            state[i] = kSbox[state[i]];
        }
    }

    static void shiftRows(std::uint8_t state[16]) {
        std::uint8_t old[16];
        std::memcpy(old, state, 16);
        for (std::size_t row = 0; row < 4; ++row) {
            for (std::size_t column = 0; column < 4; ++column) {
                state[row + 4 * column] =
                    old[row + 4 * ((column + row) % 4)];
            }
        }
    }

    static std::uint8_t xtime(std::uint8_t value) {
        return static_cast<std::uint8_t>((value << 1) ^ ((value & 0x80U) ? 0x1BU : 0x00U));
    }

    static void mixColumns(std::uint8_t state[16]) {
        for (std::size_t column = 0; column < 4; ++column) {
            std::uint8_t* a = state + 4 * column;
            const std::uint8_t t = static_cast<std::uint8_t>(a[0] ^ a[1] ^ a[2] ^ a[3]);
            const std::uint8_t a01 = static_cast<std::uint8_t>(a[0] ^ a[1]);
            const std::uint8_t a12 = static_cast<std::uint8_t>(a[1] ^ a[2]);
            const std::uint8_t a23 = static_cast<std::uint8_t>(a[2] ^ a[3]);
            const std::uint8_t a30 = static_cast<std::uint8_t>(a[3] ^ a[0]);
            a[0] ^= static_cast<std::uint8_t>(t ^ xtime(a01));
            a[1] ^= static_cast<std::uint8_t>(t ^ xtime(a12));
            a[2] ^= static_cast<std::uint8_t>(t ^ xtime(a23));
            a[3] ^= static_cast<std::uint8_t>(t ^ xtime(a30));
        }
    }
};

inline void ccmCounterBlock(const std::array<std::uint8_t, 12>& nonce,
                            std::uint32_t counter,
                            std::uint8_t block[16],
                            std::uint8_t flags) {
    block[0] = flags;
    std::memcpy(block + 1, nonce.data(), 12);
    block[13] = static_cast<std::uint8_t>((counter >> 16) & 0xFF);
    block[14] = static_cast<std::uint8_t>((counter >> 8) & 0xFF);
    block[15] = static_cast<std::uint8_t>(counter & 0xFF);
}

inline std::vector<std::uint8_t> ccmKeystream(const AesEcb& aes,
                                             const std::array<std::uint8_t, 12>& nonce,
                                             std::size_t length) {
    std::vector<std::uint8_t> keystream;
    keystream.reserve(length);
    for (std::uint32_t counter = 1; keystream.size() < length; ++counter) {
        std::uint8_t block[16];
        ccmCounterBlock(nonce, counter, block, 0x02);
        std::uint8_t encrypted[16];
        aes.encryptBlock(block, encrypted);
        const std::size_t take = std::min<std::size_t>(16, length - keystream.size());
        keystream.insert(keystream.end(), encrypted, encrypted + take);
    }
    return keystream;
}

inline std::array<std::uint8_t, 16> ccmComputeTag(
    const AesEcb& aes,
    const std::array<std::uint8_t, 12>& nonce,
    const std::vector<std::uint8_t>& aad,
    const std::vector<std::uint8_t>& message) {
    std::uint8_t mac[16]{};
    std::uint8_t block[16]{};

    const std::uint8_t flags = static_cast<std::uint8_t>((aad.empty() ? 0x00 : 0x40) |
                                                        (7U << 3) | 0x02U);
    block[0] = flags;
    std::memcpy(block + 1, nonce.data(), 12);
    block[13] = 0;
    block[14] = static_cast<std::uint8_t>((message.size() >> 8) & 0xFF);
    block[15] = static_cast<std::uint8_t>(message.size() & 0xFF);
    for (int i = 0; i < 16; ++i) mac[i] ^= block[i];
    std::uint8_t encrypted[16];
    aes.encryptBlock(mac, encrypted);
    std::memcpy(mac, encrypted, 16);

    auto processBytes = [&](const std::vector<std::uint8_t>& bytes, bool length_prefix) {
        std::vector<std::uint8_t> formatted;
        if (length_prefix) {
            formatted.push_back(static_cast<std::uint8_t>((aad.size() >> 8) & 0xFF));
            formatted.push_back(static_cast<std::uint8_t>(aad.size() & 0xFF));
        }
        formatted.insert(formatted.end(), bytes.begin(), bytes.end());
        while (formatted.size() % 16 != 0) formatted.push_back(0);
        for (std::size_t offset = 0; offset < formatted.size(); offset += 16) {
            for (int i = 0; i < 16; ++i) mac[i] ^= formatted[offset + i];
            aes.encryptBlock(mac, encrypted);
            std::memcpy(mac, encrypted, 16);
        }
    };

    if (!aad.empty()) processBytes(aad, true);
    processBytes(message, false);

    std::uint8_t tagCounter[16];
    ccmCounterBlock(nonce, 0, tagCounter, 0x02);
    aes.encryptBlock(tagCounter, encrypted);
    std::array<std::uint8_t, 16> tag{};
    for (int i = 0; i < 16; ++i) tag[i] = static_cast<std::uint8_t>(mac[i] ^ encrypted[i]);
    return tag;
}

inline std::vector<std::uint8_t> ccmSeal(
    const std::vector<std::uint8_t>& key,
    const std::array<std::uint8_t, 12>& nonce,
    const std::vector<std::uint8_t>& plaintext,
    std::array<std::uint8_t, 16>& tag,
    const std::vector<std::uint8_t>& aad = {}) {
    AesEcb aes(key);
    tag = ccmComputeTag(aes, nonce, aad, plaintext);
    const std::vector<std::uint8_t> keystream = ccmKeystream(aes, nonce, plaintext.size());
    std::vector<std::uint8_t> ciphertext(plaintext.size());
    for (std::size_t i = 0; i < plaintext.size(); ++i) {
        ciphertext[i] = static_cast<std::uint8_t>(plaintext[i] ^ keystream[i]);
    }
    return ciphertext;
}

inline bool ccmDecryptCallback(const bitlocker::CcmRequest& request,
                               bitlocker::CcmOutput& output) {
    if (request.key == nullptr || request.key_size != 32 ||
        request.nonce == nullptr || request.nonce_size != bitlocker::kNonceSize ||
        request.mac == nullptr || request.mac_size != bitlocker::kMacSize) {
        return false;
    }

    const std::vector<std::uint8_t> key(request.key, request.key + request.key_size);
    std::array<std::uint8_t, 12> nonce{};
    std::memcpy(nonce.data(), request.nonce, 12);
    std::vector<std::uint8_t> aad;
    if (request.aad != nullptr && request.aad_size != 0) {
        aad.assign(request.aad, request.aad + request.aad_size);
    }
    const std::vector<std::uint8_t> ciphertext(
        request.ciphertext, request.ciphertext + request.ciphertext_size);

    AesEcb aes(key);
    const std::vector<std::uint8_t> keystream =
        ccmKeystream(aes, nonce, ciphertext.size());
    output.plaintext.resize(ciphertext.size());
    for (std::size_t i = 0; i < ciphertext.size(); ++i) {
        output.plaintext[i] =
            static_cast<std::uint8_t>(ciphertext[i] ^ keystream[i]);
    }
    output.computed_mac =
        ccmComputeTag(aes, nonce, aad, output.plaintext);
    output.operation_succeeded = true;
    return true;
}

inline bitlocker::AesCcmDecryptCallback aesCcmCallback() {
    return [](const bitlocker::CcmRequest& request,
              bitlocker::CcmOutput& output) {
        return ccmDecryptCallback(request, output);
    };
}

inline bitlocker::CryptoHost makeCryptoHost() {
    return bitlocker::CryptoHost{sha256Callback(), aesCcmCallback()};
}

}  // namespace testcrypto

#endif
