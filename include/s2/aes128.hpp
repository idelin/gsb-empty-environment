#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "s2/error.hpp"
#include "s2/bytes.hpp"

namespace s2 {

using Aes128Key = std::array<Byte, 16>;
using AesBlock = std::array<Byte, 16>;

class Aes128Cipher {
public:
    explicit Aes128Cipher(const Aes128Key& key);

    void encryptBlock(const AesBlock& input, AesBlock& output) const;
    void decryptBlock(const AesBlock& input, AesBlock& output) const;

    void encryptBlock(const Byte* input, Byte* output) const;
    void decryptBlock(const Byte* input, Byte* output) const;

private:
    std::array<Byte, 176> round_keys_{};
};

S2Status aesEcbEncrypt(const Aes128Key& key, ByteSpan blocks, ByteVector& output);
S2Status aesEcbDecrypt(const Aes128Key& key, ByteSpan blocks, ByteVector& output);

}  // namespace s2
