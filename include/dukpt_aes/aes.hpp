#pragma once

#include "dukpt_aes/bytes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace dukpt {

enum class Padding { None, Pkcs7 };

class Aes {
 public:
  static constexpr std::size_t BLOCK_SIZE = 16;

  explicit Aes(ByteView key);

  void encrypt_block(const Byte input[BLOCK_SIZE], Byte output[BLOCK_SIZE]) const;
  void decrypt_block(const Byte input[BLOCK_SIZE], Byte output[BLOCK_SIZE]) const;

 private:
  std::array<Byte, 240> round_keys_{};
  int rounds_ = 0;
};

Bytes aes_ecb_encrypt_blocks(ByteView key, ByteView plaintext);
Bytes aes_ecb_decrypt_blocks(ByteView key, ByteView ciphertext);

Bytes aes_ecb_encrypt_pkcs7(ByteView key, ByteView plaintext);
Bytes aes_ecb_decrypt_pkcs7(ByteView key, ByteView ciphertext);

Bytes aes_cbc_encrypt(ByteView key, ByteView iv, ByteView plaintext,
                     Padding padding = Padding::Pkcs7);
Bytes aes_cbc_decrypt(ByteView key, ByteView iv, ByteView ciphertext,
                      Padding padding = Padding::Pkcs7);

Bytes pkcs7_pad(ByteView data, std::size_t block_size = Aes::BLOCK_SIZE);
Bytes pkcs7_unpad(ByteView data, std::size_t block_size = Aes::BLOCK_SIZE);

}  // namespace dukpt
