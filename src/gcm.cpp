#include "nfcsec/crypto.hpp"
#include "nfcsec/error.hpp"

#include <cstring>

namespace nfcsec {

namespace {

// GF(2^128) multiplication used by GHASH (SP 800-38D). Blocks are treated as
// bit strings with the MSB of the first byte as bit 0; the reduction
// polynomial is represented by R = 0xe1 || 0^120.
void gf128_multiply(const std::uint8_t x[16], const std::uint8_t y[16],
                    std::uint8_t product[16]) noexcept {
    std::uint8_t value[16];
    std::uint8_t result[16] = {0};
    std::memcpy(value, y, 16);

    for (int bit = 0; bit < 128; ++bit) {
        if ((x[bit >> 3] & static_cast<std::uint8_t>(0x80u >> (bit & 7))) != 0) {
            for (int i = 0; i < 16; ++i) result[i] ^= value[i];
        }
        std::uint8_t least_significant = static_cast<std::uint8_t>(value[15] & 1u);
        for (int i = 15; i > 0; --i) {
            value[i] = static_cast<std::uint8_t>((value[i] >> 1) |
                                                 (value[i - 1] << 7));
        }
        value[0] = static_cast<std::uint8_t>(value[0] >> 1);
        if (least_significant != 0) value[0] ^= 0xE1;
    }
    std::memcpy(product, result, 16);
}

void write_be64(std::uint8_t out[8], std::uint64_t value) noexcept {
    for (int i = 0; i < 8; ++i) {
        out[i] = static_cast<std::uint8_t>((value >> (56 - 8 * i)) & 0xFF);
    }
}

// GHASH over AAD and ciphertext, returning the 16-byte authenticator.
Bytes ghash(const std::uint8_t hash_subkey[16], const Bytes& aad,
            const Bytes& ciphertext) {
    std::uint8_t accumulator[16] = {0};

    auto absorb = [&](const std::uint8_t* data, std::size_t length) {
        std::size_t offset = 0;
        while (length - offset >= 16) {
            for (int i = 0; i < 16; ++i) accumulator[i] ^= data[offset + i];
            std::uint8_t product[16];
            gf128_multiply(accumulator, hash_subkey, product);
            std::memcpy(accumulator, product, 16);
            offset += 16;
        }
        if (offset < length) {
            std::uint8_t block[16] = {0};
            std::size_t remaining = length - offset;
            std::memcpy(block, data + offset, remaining);
            for (int i = 0; i < 16; ++i) accumulator[i] ^= block[i];
            std::uint8_t product[16];
            gf128_multiply(accumulator, hash_subkey, product);
            std::memcpy(accumulator, product, 16);
        }
    };

    absorb(aad.data(), aad.size());
    absorb(ciphertext.data(), ciphertext.size());

    std::uint8_t length_block[16] = {0};
    write_be64(length_block, static_cast<std::uint64_t>(aad.size()) * 8u);
    write_be64(length_block + 8,
               static_cast<std::uint64_t>(ciphertext.size()) * 8u);
    for (int i = 0; i < 16; ++i) accumulator[i] ^= length_block[i];
    std::uint8_t product[16];
    gf128_multiply(accumulator, hash_subkey, product);

    return Bytes(product, product + 16);
}

// GCM CTR keystream. The 12-byte IV is extended with a 32-bit big-endian
// counter; the data keystream starts at counter value 2 because counter 1
// is reserved for J0 / the tag mask.
Bytes gctr_crypt(const Aes128& aes, const Bytes& iv,
                 const Bytes& input) {
    Bytes output(input.size());
    std::uint8_t counter[16];
    std::memcpy(counter, iv.data(), GCM_IV_LEN);
    counter[12] = 0;
    counter[13] = 0;
    counter[14] = 0;
    counter[15] = 2;

    std::size_t offset = 0;
    while (offset < input.size()) {
        std::uint8_t keystream[16];
        aes.encrypt_block(counter, keystream);
        std::size_t block_length = input.size() - offset;
        if (block_length > 16) block_length = 16;
        for (std::size_t i = 0; i < block_length; ++i) {
            output[offset + i] =
                static_cast<std::uint8_t>(input[offset + i] ^ keystream[i]);
        }
        std::uint32_t current = read_be32(counter + 12);
        std::uint32_t next = current + 1u;
        counter[12] = static_cast<std::uint8_t>((next >> 24) & 0xFF);
        counter[13] = static_cast<std::uint8_t>((next >> 16) & 0xFF);
        counter[14] = static_cast<std::uint8_t>((next >> 8) & 0xFF);
        counter[15] = static_cast<std::uint8_t>(next & 0xFF);
        offset += block_length;
    }
    return output;
}

Bytes j0_mask(const Aes128& aes, const Bytes& iv) {
    std::uint8_t j0[16];
    std::memcpy(j0, iv.data(), GCM_IV_LEN);
    j0[12] = 0;
    j0[13] = 0;
    j0[14] = 0;
    j0[15] = 1;
    Bytes mask(16);
    aes.encrypt_block(j0, mask.data());
    return mask;
}

}  // namespace

GcmSealed aes128gcm_seal(const Bytes& key, const Bytes& iv,
                          const Bytes& plaintext,
                          const Bytes& associated_data) {
    if (key.size() != AES128_KEY_LEN) {
        fail(ErrorCode::CryptoError, "AES-128-GCM key must be 16 bytes");
    }
    if (iv.size() != GCM_IV_LEN) {
        fail(ErrorCode::CryptoError, "AES-128-GCM IV must be 12 bytes");
    }

    Aes128 aes(key);
    const std::uint8_t zero_block[16] = {0};
    std::uint8_t hash_subkey[16];
    aes.encrypt_block(zero_block, hash_subkey);

    Bytes ciphertext = gctr_crypt(aes, iv, plaintext);
    Bytes authenticator = ghash(hash_subkey, associated_data, ciphertext);
    Bytes mask = j0_mask(aes, iv);

    Bytes tag(GCM_TAG_LEN);
    for (std::size_t i = 0; i < GCM_TAG_LEN; ++i) {
        tag[i] = static_cast<std::uint8_t>(authenticator[i] ^ mask[i]);
    }

    return GcmSealed{std::move(ciphertext), std::move(tag)};
}

Bytes aes128gcm_open(const Bytes& key, const Bytes& iv,
                     const Bytes& ciphertext, const Bytes& tag,
                     const Bytes& associated_data) {
    if (key.size() != AES128_KEY_LEN) {
        fail(ErrorCode::CryptoError, "AES-128-GCM key must be 16 bytes");
    }
    if (iv.size() != GCM_IV_LEN) {
        fail(ErrorCode::CryptoError, "AES-128-GCM IV must be 12 bytes");
    }
    if (tag.size() != GCM_TAG_LEN) {
        fail(ErrorCode::CryptoError, "AES-128-GCM tag must be 16 bytes");
    }

    Aes128 aes(key);
    const std::uint8_t zero_block[16] = {0};
    std::uint8_t hash_subkey[16];
    aes.encrypt_block(zero_block, hash_subkey);

    Bytes authenticator = ghash(hash_subkey, associated_data, ciphertext);
    Bytes mask = j0_mask(aes, iv);

    std::uint8_t expected_tag[GCM_TAG_LEN];
    for (std::size_t i = 0; i < GCM_TAG_LEN; ++i) {
        expected_tag[i] =
            static_cast<std::uint8_t>(authenticator[i] ^ mask[i]);
    }

    if (!constant_time_equal(expected_tag, tag.data(), GCM_TAG_LEN)) {
        fail(ErrorCode::AuthenticationFailed,
             "AES-128-GCM authentication tag verification failed");
    }

    return gctr_crypt(aes, iv, ciphertext);
}

}  // namespace nfcsec
