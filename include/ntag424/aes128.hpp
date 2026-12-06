#pragma once

#include "ntag424/bytes.hpp"

#include <array>

namespace ntag424 {

class Aes128 {
public:
    explicit Aes128(const Bytes& key);
    explicit Aes128(const std::array<Byte, 16>& key);

    void encryptBlock(const Byte input[16], Byte output[16]) const;
    void decryptBlock(const Byte input[16], Byte output[16]) const;

    Bytes encryptBlock(const Bytes& block) const;
    Bytes decryptBlock(const Bytes& block) const;

private:
    std::array<Byte, 176> roundKeys_{};
};

} // namespace ntag424
