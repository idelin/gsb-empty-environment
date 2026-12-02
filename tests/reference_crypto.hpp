#ifndef NRPC_TEST_REFERENCE_CRYPTO_HPP
#define NRPC_TEST_REFERENCE_CRYPTO_HPP

#include <cstddef>
#include <cstdint>

#include "nrpc/secure_channel.hpp"

namespace nrpc_test {

void sha256(const std::uint8_t* data, std::size_t length, std::uint8_t digest[32]);

void hmac_sha256(const std::uint8_t* key,
                 std::size_t key_length,
                 const std::uint8_t* message,
                 std::size_t message_length,
                 std::uint8_t digest[32]);

bool aes128_cfb8_encrypt(const nrpc::SessionKey& key,
                         const std::array<std::uint8_t, 16>& iv,
                         const std::uint8_t* input,
                         std::size_t input_length,
                         std::uint8_t* output);

nrpc::CryptoCallbacks make_callbacks();

}  // namespace nrpc_test

#endif
