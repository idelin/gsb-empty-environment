#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace rfid::aes {

using AesKey = std::array<std::uint8_t, 16>;
using AesBlock = std::array<std::uint8_t, 16>;
using ByteVector = std::vector<std::uint8_t>;

// Self-contained FIPS 197 AES-128.  All protocol blocks are exactly 128 bits.
class Aes128 {
public:
    explicit Aes128(const AesKey& key);

    AesBlock encryptBlock(const AesBlock& block) const;
    AesBlock decryptBlock(const AesBlock& block) const;

    // ECB helpers.  Input lengths must be a multiple of 16 bytes.
    ByteVector ecbEncrypt(const ByteVector& plaintext) const;
    ByteVector ecbDecrypt(const ByteVector& ciphertext) const;
    void ecbEncryptBlocks(const std::uint8_t* input, std::size_t blockCount,
                          std::uint8_t* output) const;
    void ecbDecryptBlocks(const std::uint8_t* input, std::size_t blockCount,
                          std::uint8_t* output) const;

    // Standard CBC chaining with a caller-supplied 128-bit IV.
    ByteVector cbcEncrypt(const ByteVector& plaintext, const AesBlock& iv) const;
    ByteVector cbcDecrypt(const ByteVector& ciphertext, const AesBlock& iv) const;
    void cbcEncryptBlocks(const std::uint8_t* input, std::size_t blockCount,
                          const AesBlock& iv, std::uint8_t* output) const;
    void cbcDecryptBlocks(const std::uint8_t* input, std::size_t blockCount,
                          const AesBlock& iv, std::uint8_t* output) const;

    static AesBlock xorBlocks(const AesBlock& left, const AesBlock& right);
    static bool constantTimeEqual(const AesBlock& left, const AesBlock& right);

private:
    std::array<std::uint8_t, 176> roundKeys_{};
};

}  // namespace rfid::aes
