#pragma once

#include "pkmv2/bytes.hpp"

namespace pkmv2 {

FixedBytes<kCmacTagSize> aesCmac(const FixedBytes<kAes128KeySize>& key,
                                 const Byte* message, std::size_t length);

FixedBytes<kCmacTagSize> aesCmac(const FixedBytes<kAes128KeySize>& key,
                                 const Bytes& message);

bool verifyAesCmac(const FixedBytes<kAes128KeySize>& key,
                   const Byte* message, std::size_t length,
                   const FixedBytes<kCmacTagSize>& expected);

bool verifyAesCmac(const FixedBytes<kAes128KeySize>& key,
                   const Bytes& message,
                   const FixedBytes<kCmacTagSize>& expected);

}  // namespace pkmv2
