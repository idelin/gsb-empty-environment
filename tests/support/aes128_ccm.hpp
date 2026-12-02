// Test-only, dependency-free AES-128 block cipher and AES-128-CCM
// (RFC 3610 / NIST SP 800-38C) implementation used to produce valid KNX
// Secure Wrapper vectors and to drive the library's injected CCM callback.
//
// It supports the KNX Secure 14-octet nonce (CCM length field L = 1) as well
// as the conventional 13-octet nonce (L = 2), with a 16-octet MIC.

#pragma once

#include "knx_firewall/common.hpp"
#include "knx_firewall/secure_wrapper.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace knxtest {

using knxfw::Byte;
using knxfw::ByteVector;
using knxfw::ByteView;

using Aes128Key = std::array<Byte, 16>;
using AesBlock = std::array<Byte, 16>;

// AES-128 single-block encryption (FIPS 197).
AesBlock aes128EncryptBlock(const Aes128Key& key, const AesBlock& block);

struct CcmSealed {
    ByteVector ciphertext;  // same length as plaintext
    ByteVector mac;         // macLength octets (16 for KNX Secure)
};

// AES-128-CCM seal. nonce length must be 7..14 (L = 15 - nonce length).
CcmSealed ccmEncrypt(const Aes128Key& key, ByteView nonce, ByteView associatedData,
                     ByteView plaintext, std::size_t macLength = 16);

// AES-128-CCM open/verify. Returns the plaintext only when the MIC is valid.
std::optional<ByteVector> ccmVerifyDecrypt(
    const Aes128Key& key, ByteView nonce, ByteView associatedData,
    ByteView ciphertext, ByteView mac, std::size_t macLength = 16);

// Adapt the CCM verify/decrypt routine to the library callback contract.
knxfw::CcmVerifyDecryptCallback makeCcmCallback(const Aes128Key& key);

}  // namespace knxtest
