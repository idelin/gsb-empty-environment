#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "calypso/common.hpp"

namespace calypso {

using AesBlock = Key16;

class Aes128 {
public:
    explicit Aes128(const Key16& key);

    AesBlock encryptBlock(const AesBlock& block) const;
    AesBlock decryptBlock(const AesBlock& block) const;

private:
    std::array<Byte, 176> round_keys_{};
};

Bytes padIso7816Zero80(const Bytes& plaintext);
Bytes padIso7816Zero80(const Byte* data, std::size_t size);
Bytes unpadIso7816Zero80(const Bytes& padded);

Bytes aesCbcEncrypt(const Key16& key, const AesBlock& iv, const Bytes& plaintext,
                    bool apply_padding = true);
Bytes aesCbcDecrypt(const Key16& key, const AesBlock& iv, const Bytes& ciphertext,
                    bool remove_padding = true);

class AesCmac {
public:
    explicit AesCmac(const Key16& key);

    void update(const Byte* data, std::size_t size);
    void update(const Bytes& data);

    Key16 finalize();

    static Key16 mac(const Key16& key, const Bytes& message);
    static Key16 mac(const Key16& key, const Byte* data, std::size_t size);

private:
    void processBlock(const AesBlock& block);
    void deriveSubkeys();

    Aes128 cipher_;
    AesBlock subkey1_{};
    AesBlock subkey2_{};
    AesBlock chaining_{};
    Bytes pending_;
    std::size_t total_length_ = 0;
    bool finalized_ = false;
};

Key16 aesCmac(const Key16& key, const Bytes& message);
Key16 aesCmac(const Key16& key, const Byte* data, std::size_t size);

Bytes randomBytes(std::size_t length);

}  // namespace calypso
