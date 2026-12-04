#include "gpsk/crypto.h"

#include <algorithm>
#include <cstring>

namespace gpsk {
namespace {

void generate_subkeys(const Aes128& aes,
                      std::uint8_t k1[16],
                      std::uint8_t k2[16]) noexcept {
    std::uint8_t zero[16]{};
    std::uint8_t l[16]{};
    aes.encrypt_block(zero, l);

    for (std::size_t i = 0; i < 16; ++i) {
        const std::uint8_t carry = static_cast<std::uint8_t>(
            i + 1 < 16 ? (l[i + 1] >> 7) : 0);
        k1[i] = static_cast<std::uint8_t>((l[i] << 1) | carry);
    }
    if ((l[0] & 0x80U) != 0) {
        k1[15] ^= 0x87U;
    }

    for (std::size_t i = 0; i < 16; ++i) {
        const std::uint8_t carry = static_cast<std::uint8_t>(
            i + 1 < 16 ? (k1[i + 1] >> 7) : 0);
        k2[i] = static_cast<std::uint8_t>((k1[i] << 1) | carry);
    }
    if ((k1[0] & 0x80U) != 0) {
        k2[15] ^= 0x87U;
    }

    secure_zero(l, sizeof(l));
}

} // namespace

void aes_cmac_128(const Aes128& aes,
                  const std::uint8_t* message,
                  std::size_t message_len,
                  std::uint8_t out[16]) {
    std::uint8_t k1[16]{};
    std::uint8_t k2[16]{};
    std::uint8_t x[16]{};
    std::uint8_t block[16]{};

    generate_subkeys(aes, k1, k2);

    const std::size_t blocks =
        message_len == 0 ? 1 : (message_len + 15) / 16;

    for (std::size_t i = 0; i < blocks - 1; ++i) {
        for (std::size_t j = 0; j < 16; ++j) {
            block[j] = static_cast<std::uint8_t>(
                x[j] ^ message[i * 16 + j]);
        }
        aes.encrypt_block(block, x);
    }

    std::memset(block, 0, sizeof(block));
    const std::size_t tail =
        message_len == 0 ? 0 : message_len - (blocks - 1) * 16;
    if (tail > 0) {
        std::memcpy(block, message + (blocks - 1) * 16, tail);
    }

    if (message_len != 0 && tail == 16) {
        for (std::size_t j = 0; j < 16; ++j) {
            block[j] ^= k1[j];
        }
    } else {
        block[tail] = 0x80U;
        for (std::size_t j = 0; j < 16; ++j) {
            block[j] ^= k2[j];
        }
    }

    for (std::size_t j = 0; j < 16; ++j) {
        block[j] ^= x[j];
    }
    aes.encrypt_block(block, out);

    secure_zero(k1, sizeof(k1));
    secure_zero(k2, sizeof(k2));
    secure_zero(x, sizeof(x));
    secure_zero(block, sizeof(block));
}

void aes_cmac_128(const std::uint8_t key[16],
                  const std::uint8_t* message,
                  std::size_t message_len,
                  std::uint8_t out[16]) {
    const Aes128 aes(key);
    aes_cmac_128(aes, message, message_len, out);
}

Bytes gkdf_128(const std::uint8_t key[16],
               const std::uint8_t* seed,
               std::size_t seed_len,
               std::size_t out_len) {
    Bytes output(out_len);
    if (out_len == 0) {
        return output;
    }

    const Aes128 aes(key);
    Bytes input;
    input.reserve(seed_len + 2);
    std::uint8_t mac[16]{};
    std::size_t produced = 0;
    const std::size_t blocks = (out_len + 15) / 16;

    for (std::size_t i = 1; i <= blocks; ++i) {
        if (i > 0xffffU) {
            secure_zero(output.data(), output.size());
            return {};
        }
        input.clear();
        input.push_back(static_cast<std::uint8_t>((i >> 8) & 0xffU));
        input.push_back(static_cast<std::uint8_t>(i & 0xffU));
        if (seed_len > 0) {
            input.insert(input.end(), seed, seed + seed_len);
        }
        aes_cmac_128(aes, input.data(), input.size(), mac);

        const std::size_t take = std::min<std::size_t>(16, out_len - produced);
        std::memcpy(output.data() + produced, mac, take);
        produced += take;
    }

    secure_zero(mac, sizeof(mac));
    secure_zero(input.data(), input.size());
    return output;
}

} // namespace gpsk
