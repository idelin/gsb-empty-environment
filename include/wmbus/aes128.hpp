#pragma once

#include "wmbus/bytes.hpp"

#include <cstddef>
#include <cstdint>

namespace wmbus {

// Standard AES-128 block cipher (FIPS-197). Key must be exactly 16 bytes.
// Instances are cheap to construct and safe to share across calls (const).
class Aes128 {
public:
    Aes128() = default;

    // Constructs from a 16-byte key; callers must ensure key.size() == 16.
    explicit Aes128(const Bytes& key);
    explicit Aes128(const Byte key[16]);

    bool valid() const { return valid_; }

    // Both buffers must point to at least 16 bytes.
    void encryptBlock(const Byte input[16], Byte output[16]) const;
    void decryptBlock(const Byte input[16], Byte output[16]) const;

private:
    Byte round_keys_[11][16]{};
    bool valid_ = false;
};

// AES-128-CBC over data whose length is a positive multiple of 16.
// The IV must be exactly 16 bytes. Returns an empty vector on bad arguments.
Bytes aesCbcEncrypt(const Bytes& key, const Byte iv[16], ByteView data);
Bytes aesCbcDecrypt(const Bytes& key, const Byte iv[16], ByteView data);

// Convenience overloads with a 16-byte IV vector.
Bytes aesCbcEncrypt(const Bytes& key, const Bytes& iv, ByteView data);
Bytes aesCbcDecrypt(const Bytes& key, const Bytes& iv, ByteView data);

} // namespace wmbus
