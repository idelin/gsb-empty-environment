#pragma once

#include "nas5g/types.hpp"

#include <cstddef>
#include <cstdint>

namespace nas5g {

// AES-CMAC per RFC 4493 (the MAC mode underlying 3GPP 128-NIA2 / EIA2).
// Writes the full 16-byte CMAC tag to `mac`; NAS truncates it to 4 octets.
void aesCmacCompute(const uint8_t key[16], const uint8_t* message,
                    size_t messageLength, uint8_t mac[16]);

void aesCmacCompute(const Key128& key, const ByteVector& message,
                    uint8_t mac[16]);

}  // namespace nas5g
