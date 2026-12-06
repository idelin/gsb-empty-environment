#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "s2/aes128.hpp"
#include "s2/bytes.hpp"
#include "s2/error.hpp"

namespace s2 {

inline constexpr std::size_t kCcmNonceSize = 13;
inline constexpr std::size_t kCcmTagSize = 8;

using CcmNonce = std::array<Byte, kCcmNonceSize>;
using CcmTag = std::array<Byte, kCcmTagSize>;

S2Status ccmSeal(const Aes128Key& key, const CcmNonce& nonce, ByteSpan aad,
                 ByteSpan plaintext, ByteVector& ciphertext, CcmTag& tag);

S2Status ccmOpen(const Aes128Key& key, const CcmNonce& nonce, ByteSpan aad,
                 ByteSpan ciphertext, const CcmTag& tag, ByteVector& plaintext);

}  // namespace s2
