#ifndef ZRTP_AES_CFB_HPP
#define ZRTP_AES_CFB_HPP

#include <array>

#include "bytes.hpp"
#include "error.hpp"

namespace zrtp {

// AES block encryption used by RFC 6189 Confirm CFB encryption. Supports
// AES-128 and AES-256 keys.
Result<std::array<std::uint8_t, 16>> aes_encrypt_block(ByteView key,
                                                      ByteView block);

Result<Bytes> aes_cfb128_decrypt(ByteView key,
                                const std::array<std::uint8_t, 16>& iv,
                                ByteView ciphertext);

Result<Bytes> aes_cfb128_encrypt(ByteView key,
                                const std::array<std::uint8_t, 16>& iv,
                                ByteView plaintext);

}  // namespace zrtp

#endif  // ZRTP_AES_CFB_HPP
