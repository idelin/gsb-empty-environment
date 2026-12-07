#pragma once

#include "pkmv2/bytes.hpp"

namespace pkmv2 {

class Aes128 {
public:
    explicit Aes128(const FixedBytes<kAes128KeySize>& key);

    void encryptBlock(const Byte plaintext[kAesBlockSize],
                      Byte ciphertext[kAesBlockSize]) const;

    static FixedBytes<kAesBlockSize> encryptBlock(
        const FixedBytes<kAes128KeySize>& key,
        const FixedBytes<kAesBlockSize>& plaintext);

private:
    FixedBytes<11 * kAesBlockSize> roundKeys_{};
};

}  // namespace pkmv2
