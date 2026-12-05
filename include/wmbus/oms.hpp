#pragma once

#include "wmbus/types.hpp"

#include <cstdint>

namespace wmbus {

constexpr std::size_t kAesBlockSize = 16;
constexpr std::size_t kMode5MarkerLength = 2;
constexpr Byte kMode5Marker0 = 0x2F; // '/'
constexpr Byte kMode5Marker1 = 0x2F; // '/'
constexpr std::size_t kMacTruncatedLength = 8;

// Builds the 16-byte mode-5 IV: M-field(2) || A-field(6) || ACC(1) followed
// by seven zero bytes. The first nine bytes are exactly the wire fields named
// in EN 13757-4 / OMS mode 5; zero padding extends them to one AES block.
Bytes buildMode5Iv(const DeviceAddress& address, Byte accessNumber);

// PKCS#7-style padding to a 16-byte boundary (always adds 1..16 bytes).
Bytes padAesBlocks(ByteView plaintext);

// Validates and removes block padding. Returns Err::BadPadding on any
// inconsistency (length, pad value range or pad byte content).
Result<Bytes> unpadAesBlocks(ByteView padded);

// OMS v4 mode-7 per-frame key derivation.
//   K_enc = AES-CMAC(MK, 0x00 || MCR(4, big-endian) || DeviceID(4) || M-field(2))
//   K_mac = AES-CMAC(MK, 0x01 || MCR(4, big-endian) || DeviceID(4) || M-field(2))
// The MCR bytes are the canonical big-endian encoding of the 32-bit counter
// and are exactly the bytes carried in the AFL MCR field.
struct Mode7Keys {
    Bytes kEnc;
    Bytes kMac;
};

Result<Mode7Keys> deriveMode7Keys(const Bytes& masterKey16,
                                 const DeviceAddress& address,
                                 std::uint32_t mcr);

// Computes the 8-byte truncated AES-CMAC over the complete encrypted
// application layer (the N*16 ciphertext bytes following the TPL header).
Bytes computeMode7Mac(const Bytes& kMac16, ByteView ciphertext);

// Mode 5 seal: prepend 0x2F2F marker, pad, AES-128-CBC with the derived IV.
// Returns the ciphertext (length multiple of 16).
Result<Bytes> sealMode5(const Bytes& masterKey16, const DeviceAddress& address,
                        Byte accessNumber, ByteView applicationPayload);

// Mode 5 open: CBC decrypt, validate padding and the leading 0x2F2F marker,
// return the recovered application payload (marker and padding stripped).
Result<Bytes> openMode5(const Bytes& masterKey16, const DeviceAddress& address,
                        Byte accessNumber, ByteView ciphertext);

// Mode 7 seal: derive K_enc/K_mac from MCR, build marker+padding plaintext,
// CBC encrypt with the all-zero IV under K_enc, and return ciphertext plus
// the 8-byte truncated CMAC tag.
struct Mode7Sealed {
    Bytes ciphertext;
    Bytes mac; // 8 bytes
    Mode7Keys keys;
};

Result<Mode7Sealed> sealMode7(const Bytes& masterKey16,
                              const DeviceAddress& address,
                              std::uint32_t mcr, ByteView applicationPayload);

// Mode 7 open: derive keys, verify the 8-byte MAC in constant time BEFORE
// decryption, then CBC decrypt with the zero IV and validate marker/padding.
Result<Bytes> openMode7(const Bytes& masterKey16, const DeviceAddress& address,
                        std::uint32_t mcr, ByteView ciphertext, ByteView mac8);

} // namespace wmbus
