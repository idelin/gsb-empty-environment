#include "sdls/crypto.hpp"

#include <algorithm>
#include <cstring>

namespace sdls {
namespace {

using Block = std::array<std::uint8_t, kAesBlockSize>;

void xorBlock(std::uint8_t* dst, const std::uint8_t* src) noexcept {
    for (std::size_t i = 0; i < kAesBlockSize; ++i) {
        dst[i] ^= src[i];
    }
}

void ghashMultiply(std::uint8_t* result,
                   const std::uint8_t* value,
                   const std::uint8_t* hash_key) noexcept {
    std::uint8_t product[kAesBlockSize] = {};
    std::uint8_t running[kAesBlockSize] = {};
    std::memcpy(running, hash_key, kAesBlockSize);

    for (std::size_t bit = 0; bit < 128; ++bit) {
        if (((value[bit / 8] >> (7U - (bit % 8))) & 1U) != 0U) {
            xorBlock(product, running);
        }
        const bool least_significant = (running[15] & 1U) != 0U;
        for (std::size_t i = 15; i > 0; --i) {
            running[i] = static_cast<std::uint8_t>(
                (running[i] >> 1U) | ((running[i - 1] & 1U) << 7U));
        }
        running[0] = static_cast<std::uint8_t>(running[0] >> 1U);
        if (least_significant) {
            running[0] ^= 0xE1U;
        }
    }
    std::memcpy(result, product, kAesBlockSize);
    secureZero(product, sizeof(product));
    secureZero(running, sizeof(running));
}

void ghashBlock(std::uint8_t* state, const std::uint8_t* hash_key, const std::uint8_t* block) noexcept {
    xorBlock(state, block);
    ghashMultiply(state, state, hash_key);
}

void ghashPadded(std::uint8_t* state,
                 const std::uint8_t* hash_key,
                 const std::uint8_t* data,
                 std::size_t size) noexcept {
    while (size >= kAesBlockSize) {
        ghashBlock(state, hash_key, data);
        data += kAesBlockSize;
        size -= kAesBlockSize;
    }
    if (size != 0) {
        std::uint8_t block[kAesBlockSize] = {};
        std::memcpy(block, data, size);
        ghashBlock(state, hash_key, block);
        secureZero(block, sizeof(block));
    }
}

void computeGhash(const std::uint8_t* hash_key,
                  const std::uint8_t* aad,
                  std::size_t aad_size,
                  const std::uint8_t* ciphertext,
                  std::size_t ciphertext_size,
                  std::uint8_t* output) noexcept {
    std::uint8_t state[kAesBlockSize] = {};
    ghashPadded(state, hash_key, aad, aad_size);
    ghashPadded(state, hash_key, ciphertext, ciphertext_size);

    std::uint8_t lengths[kAesBlockSize] = {};
    const std::uint64_t aad_bits = static_cast<std::uint64_t>(aad_size) * 8U;
    const std::uint64_t ciphertext_bits = static_cast<std::uint64_t>(ciphertext_size) * 8U;
    for (std::size_t i = 0; i < 8; ++i) {
        lengths[7 - i] = static_cast<std::uint8_t>(aad_bits >> (8U * i));
        lengths[15 - i] = static_cast<std::uint8_t>(ciphertext_bits >> (8U * i));
    }
    ghashBlock(state, hash_key, lengths);
    std::memcpy(output, state, kAesBlockSize);
    secureZero(state, sizeof(state));
    secureZero(lengths, sizeof(lengths));
}

void incrementCounter(std::uint8_t counter[kAesBlockSize]) noexcept {
    for (std::size_t i = kAesBlockSize; i > 12; --i) {
        ++counter[i - 1];
        if (counter[i - 1] != 0U) {
            break;
        }
    }
}

void makeInitialCounter(const GcmIv& iv, std::uint8_t counter[kAesBlockSize]) noexcept {
    std::memcpy(counter, iv.data(), iv.size());
    counter[12] = 0;
    counter[13] = 0;
    counter[14] = 0;
    counter[15] = 1;
}

bool computeTag(const Aes128Key& key,
                const GcmIv& iv,
                const std::uint8_t* aad,
                std::size_t aad_size,
                const std::uint8_t* ciphertext,
                std::size_t ciphertext_size,
                AuthTag& tag) {
    Aes128 aes(key);
    std::uint8_t initial_counter[kAesBlockSize] = {};
    std::uint8_t hash_key[kAesBlockSize] = {};
    std::uint8_t zero_block[kAesBlockSize] = {};
    std::uint8_t ghash[kAesBlockSize] = {};
    std::uint8_t encrypted_counter[kAesBlockSize] = {};
    makeInitialCounter(iv, initial_counter);
    aes.encryptBlock(zero_block, hash_key);
    computeGhash(hash_key, aad, aad_size, ciphertext, ciphertext_size, ghash);
    aes.encryptBlock(initial_counter, encrypted_counter);
    for (std::size_t i = 0; i < tag.size(); ++i) {
        tag[i] = static_cast<std::uint8_t>(encrypted_counter[i] ^ ghash[i]);
    }
    secureZero(initial_counter, sizeof(initial_counter));
    secureZero(zero_block, sizeof(zero_block));
    secureZero(hash_key, sizeof(hash_key));
    secureZero(ghash, sizeof(ghash));
    secureZero(encrypted_counter, sizeof(encrypted_counter));
    return true;
}

void shiftLeftOne(std::uint8_t* block) noexcept {
    std::uint8_t carry = 0;
    for (std::size_t i = kAesBlockSize; i > 0; --i) {
        const std::uint8_t next_carry = static_cast<std::uint8_t>(block[i - 1] >> 7U);
        block[i - 1] = static_cast<std::uint8_t>((block[i - 1] << 1U) | carry);
        carry = next_carry;
    }
}

} // namespace

bool Aes128Gcm::encrypt(const Aes128Key& key,
                        const GcmIv& iv,
                        const std::uint8_t* aad,
                        std::size_t aad_size,
                        const std::uint8_t* plaintext,
                        std::size_t plaintext_size,
                        std::vector<std::uint8_t>& ciphertext,
                        AuthTag& tag) {
    Aes128 aes(key);
    std::uint8_t counter[kAesBlockSize] = {};
    std::uint8_t key_stream[kAesBlockSize] = {};
    makeInitialCounter(iv, counter);

    ciphertext.assign(plaintext_size, 0);
    for (std::size_t offset = 0; offset < plaintext_size; offset += kAesBlockSize) {
        incrementCounter(counter);
        aes.encryptBlock(counter, key_stream);
        const std::size_t remaining = std::min(kAesBlockSize, plaintext_size - offset);
        for (std::size_t i = 0; i < remaining; ++i) {
            ciphertext[offset + i] =
                static_cast<std::uint8_t>(plaintext[offset + i] ^ key_stream[i]);
        }
    }
    computeTag(key, iv, aad, aad_size, ciphertext.data(), ciphertext.size(), tag);
    secureZero(counter, sizeof(counter));
    secureZero(key_stream, sizeof(key_stream));
    return true;
}

bool Aes128Gcm::decrypt(const Aes128Key& key,
                        const GcmIv& iv,
                        const std::uint8_t* aad,
                        std::size_t aad_size,
                        const std::uint8_t* ciphertext,
                        std::size_t ciphertext_size,
                        const AuthTag& expected_tag,
                        std::vector<std::uint8_t>& plaintext) {
    AuthTag computed_tag{};
    computeTag(key, iv, aad, aad_size, ciphertext, ciphertext_size, computed_tag);
    const bool authenticated = constantTimeEqual(computed_tag.data(), expected_tag.data(), computed_tag.size());
    secureZero(computed_tag.data(), computed_tag.size());
    if (!authenticated) {
        plaintext.assign(ciphertext_size, 0);
        if (!plaintext.empty()) {
            secureZero(plaintext.data(), plaintext.size());
        }
        return false;
    }

    Aes128 aes(key);
    std::uint8_t counter[kAesBlockSize] = {};
    std::uint8_t key_stream[kAesBlockSize] = {};
    makeInitialCounter(iv, counter);
    plaintext.assign(ciphertext_size, 0);
    for (std::size_t offset = 0; offset < ciphertext_size; offset += kAesBlockSize) {
        incrementCounter(counter);
        aes.encryptBlock(counter, key_stream);
        const std::size_t remaining = std::min(kAesBlockSize, ciphertext_size - offset);
        for (std::size_t i = 0; i < remaining; ++i) {
            plaintext[offset + i] =
                static_cast<std::uint8_t>(ciphertext[offset + i] ^ key_stream[i]);
        }
    }
    secureZero(counter, sizeof(counter));
    secureZero(key_stream, sizeof(key_stream));
    return true;
}

void Aes128Cmac::compute(const Aes128Key& key,
                         const std::uint8_t* data,
                         std::size_t data_size,
                         AuthTag& tag) {
    Aes128 aes(key);
    std::uint8_t zero_block[kAesBlockSize] = {};
    std::uint8_t l[kAesBlockSize] = {};
    std::uint8_t k1[kAesBlockSize] = {};
    std::uint8_t k2[kAesBlockSize] = {};
    aes.encryptBlock(zero_block, l);

    std::memcpy(k1, l, kAesBlockSize);
    const bool k1_msb = (k1[0] & 0x80U) != 0U;
    shiftLeftOne(k1);
    if (k1_msb) {
        k1[15] ^= 0x87U;
    }

    std::memcpy(k2, k1, kAesBlockSize);
    const bool k2_msb = (k2[0] & 0x80U) != 0U;
    shiftLeftOne(k2);
    if (k2_msb) {
        k2[15] ^= 0x87U;
    }

    const std::size_t full_blocks = (data_size + kAesBlockSize - 1) / kAesBlockSize;
    const bool complete = data_size != 0 && (data_size % kAesBlockSize) == 0;
    std::uint8_t state[kAesBlockSize] = {};
    std::uint8_t block[kAesBlockSize] = {};
    const std::size_t state_blocks = complete ? full_blocks - 1 : (full_blocks == 0 ? 0 : full_blocks - 1);

    for (std::size_t i = 0; i < state_blocks; ++i) {
        std::memcpy(block, data + i * kAesBlockSize, kAesBlockSize);
        xorBlock(state, block);
        aes.encryptBlock(state, state);
    }

    std::memset(block, 0, kAesBlockSize);
    if (complete) {
        const std::size_t offset = state_blocks * kAesBlockSize;
        std::memcpy(block, data + offset, kAesBlockSize);
        xorBlock(block, k1);
    } else {
        const std::size_t offset = state_blocks * kAesBlockSize;
        const std::size_t remaining = data_size - offset;
        if (remaining != 0) {
            std::memcpy(block, data + offset, remaining);
        }
        block[remaining] = 0x80U;
        xorBlock(block, k2);
    }

    xorBlock(state, block);
    aes.encryptBlock(state, tag.data());
    secureZero(zero_block, sizeof(zero_block));
    secureZero(l, sizeof(l));
    secureZero(k1, sizeof(k1));
    secureZero(k2, sizeof(k2));
    secureZero(state, sizeof(state));
    secureZero(block, sizeof(block));
}

} // namespace sdls
