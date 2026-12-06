#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "bacnet/clause24/bytes.hpp"
#include "bacnet/clause24/result.hpp"

namespace bacnet::clause24 {

constexpr std::size_t kAes128KeyLength = 16;
constexpr std::size_t kAesBlockSize = 16;

// AES-128 block cipher (FIPS 197).  Instances hold the expanded round keys
// and are safe to share across threads for concurrent block operations
// (no mutable state after construction).
class Aes128 {
public:
    explicit Aes128(const std::array<Byte, kAes128KeyLength>& key);

    void encryptBlock(const Byte input[kAesBlockSize], Byte output[kAesBlockSize]) const;
    void decryptBlock(const Byte input[kAesBlockSize], Byte output[kAesBlockSize]) const;

private:
    std::array<std::uint32_t, 44> roundKeys_;
};

// CBC over whole blocks.  `blocks` size must be a non-zero multiple of 16 for
// the block-level helpers (padding is handled separately by the wrapper).
Bytes cbcEncryptBlocks(const Aes128& cipher, const std::array<Byte, kAesBlockSize>& iv,
                       ByteView blocks);

Bytes cbcDecryptBlocks(const Aes128& cipher, const std::array<Byte, kAesBlockSize>& iv,
                       ByteView blocks);

// PKCS#7 padding (RFC 5652): append N bytes each equal to N, where
// 1 <= N <= 16, so the result length is a multiple of 16.
Bytes pkcs7Pad(ByteView plaintext);

// Constant-time PKCS#7 validation and removal.  Returns false for any
// invalid pad value or inconsistent pad bytes; the check accumulates the
// mismatch over all sixteen possible pad positions without data-dependent
// early exits.
bool validPkcs7Padding(ByteView padded);
bool stripPkcs7Padding(Bytes& plaintext, ByteView padded);

// High-level AES-128-CBC with PKCS#7.  Decryption validates padding only
// after the caller has already authenticated the ciphertext (encrypt-then-
// MAC); failures are reported as PaddingInvalid.
Bytes aes128CbcEncrypt(const std::array<Byte, kAes128KeyLength>& key,
                       const std::array<Byte, kAesBlockSize>& iv, ByteView plaintext);

Result<Bytes> aes128CbcDecrypt(const std::array<Byte, kAes128KeyLength>& key,
                               const std::array<Byte, kAesBlockSize>& iv,
                               ByteView ciphertext);

// The Clause 24 wire format carries no explicit IV field.  Both peers derive
// the CBC IV deterministically from the authenticated header tuple
// (KeyRevision || KeyIdentifier || SourceDeviceInstance || MessageID ||
// Timestamp, 15 octets, zero-padded to 16) by applying AES-128 as a PRF.
// Uniqueness follows from the per-(source, key-revision) MessageID window.
std::array<Byte, kAesBlockSize> deriveWrapperIv(
    const std::array<Byte, kAes128KeyLength>& aesKey,
    std::uint8_t keyRevision, std::uint16_t keyIdentifier,
    std::uint32_t sourceDeviceInstance, std::uint32_t messageId,
    std::uint32_t timestamp);

} // namespace bacnet::clause24
