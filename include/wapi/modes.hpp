#pragma once

#include <cstdint>
#include "wapi/sm4.hpp"
#include "wapi/types.hpp"

namespace wapi {

// SM4 Output Feedback mode. The keystream is generated as
//   O_0 = IV; O_i = SM4_K(O_{i-1}); keystream block = O_i.
// Encryption and decryption are the same XOR operation.
Status sm4OfbXor(const Sm4& cipher,
                 const uint8_t iv[16],
                 const uint8_t* input,
                 std::size_t len,
                 uint8_t* output) noexcept;

// SM4 CBC-MAC over an arbitrary-length message. The final block is zero-padded
// before being fed to the last cipher invocation, so the MAC is unambiguous for
// any message length. The 16-byte tag is written to mac.
Status sm4CbcMac(const Sm4& cipher,
                 const uint8_t* message,
                 std::size_t len,
                 uint8_t mac[16]) noexcept;

// Constant-time 16-byte comparison used for tag verification.
bool constantTimeEqual16(const uint8_t a[16], const uint8_t b[16]) noexcept;

}  // namespace wapi
