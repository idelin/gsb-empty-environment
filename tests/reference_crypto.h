#ifndef MSCHAPV2_TEST_REFERENCE_CRYPTO_H
#define MSCHAPV2_TEST_REFERENCE_CRYPTO_H

#include "mschapv2/mschapv2.h"

#include <array>
#include <cstdint>

namespace testcrypto {

std::array<std::uint8_t, 16> md4(const std::uint8_t* input,
                                 std::size_t input_size);
std::array<std::uint8_t, 20> sha1(const std::uint8_t* input,
                                  std::size_t input_size);
std::array<std::uint8_t, 8> des_encrypt(
    const std::array<std::uint8_t, 8>& key,
    const std::array<std::uint8_t, 8>& plaintext);

mschapv2::CryptoBackend make_backend();

}  // namespace testcrypto

#endif  // MSCHAPV2_TEST_REFERENCE_CRYPTO_H
