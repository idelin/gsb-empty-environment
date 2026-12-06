#pragma once

#include <cstdint>

#include "gsb/yubi_otp/types.hpp"

namespace gsb::yubi {

// 纯软件 AES-128（FIPS-197），无任何第三方依赖。
// 密钥与分组均为 16 字节；out 可以与 in 指向不同缓冲区，不得与 key 别名。
void aes128_expand_key(const AesKey& key, uint8_t round_keys[176]) noexcept;

void aes128_encrypt_block(const AesKey& key, const PlaintextBlock& input,
                         PlaintextBlock& output) noexcept;

void aes128_decrypt_block(const AesKey& key, const PlaintextBlock& input,
                         PlaintextBlock& output) noexcept;

// 直接使用已扩展轮密钥的版本，便于同一密钥连续解密多块时复用密钥调度。
void aes128_encrypt_block_rk(const uint8_t round_keys[176], const uint8_t input[16],
                            uint8_t output[16]) noexcept;
void aes128_decrypt_block_rk(const uint8_t round_keys[176], const uint8_t input[16],
                            uint8_t output[16]) noexcept;

}  // namespace gsb::yubi
