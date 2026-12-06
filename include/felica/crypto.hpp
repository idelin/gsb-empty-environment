#pragma once

#include "felica/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace felica {

class Aes128 {
public:
    explicit Aes128(const Key& key) noexcept;

    void encryptBlock(const Byte in[16], Byte out[16]) const noexcept;
    void decryptBlock(const Byte in[16], Byte out[16]) const noexcept;

    Block encryptBlock(const Block& input) const noexcept;
    Block decryptBlock(const Block& input) const noexcept;

private:
    std::array<Byte, 176> round_keys_{};
};

std::vector<Byte> aes128CbcEncryptExact(const Key& key,
                                        const Block& iv,
                                        const std::vector<Byte>& plaintext);
std::vector<Byte> aes128CbcDecryptExact(const Key& key,
                                        const Block& iv,
                                        const std::vector<Byte>& ciphertext);

std::vector<Byte> aes128CbcEncryptPkcs7(const Key& key,
                                       const Block& iv,
                                       const std::vector<Byte>& plaintext);
std::vector<Byte> aes128CbcDecryptPkcs7(const Key& key,
                                       const Block& iv,
                                       const std::vector<Byte>& ciphertext);

Block aes128Cmac(const Key& key, const Byte* data, std::size_t size);
Block aes128Cmac(const Key& key, const std::vector<Byte>& data);

Mac aes128CmacTruncated8(const Key& key, const Byte* data, std::size_t size);
Mac aes128CmacTruncated8(const Key& key, const std::vector<Byte>& data);

}  // namespace felica
