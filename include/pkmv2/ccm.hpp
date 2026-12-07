#pragma once

#include "pkmv2/bytes.hpp"

namespace pkmv2 {

struct CcmOptions {
    std::size_t tagLength = kCcmTagSize;
    std::size_t lengthFieldBytes = 4;
};

Bytes ccmSeal(const FixedBytes<kAes128KeySize>& key,
              const FixedBytes<kCcmNonceLength>& nonce,
              const Bytes& associatedData,
              const Bytes& plaintext,
              const CcmOptions& options = {});

bool ccmOpen(const FixedBytes<kAes128KeySize>& key,
             const FixedBytes<kCcmNonceLength>& nonce,
             const Bytes& associatedData,
             const Bytes& sealed,
             Bytes& plaintextOut,
             const CcmOptions& options = {});

FixedBytes<kCcmNonceLength> makeWiMaxCcmNonce(std::uint16_t said,
                                              std::uint8_t eks,
                                              std::uint8_t direction,
                                              std::uint32_t wirePn);

}  // namespace pkmv2
