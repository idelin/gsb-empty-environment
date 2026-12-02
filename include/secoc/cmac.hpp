#pragma once

#include <cstddef>
#include <cstdint>

namespace secoc {

// Injected AES-CMAC callback contract.
//
// The library never implements or links a specific MAC: the integration host
// injects an AES-CMAC (or compatible) routine through this function pointer.
// The callback must compute the MAC over [message, message + message_len) with
// [key, key + key_len) and write exactly mac_out_len bytes to mac_out
// (AES-128-CMAC uses 16 bytes). Return true on success.
//
// The callback is invoked once per reconstructed FV candidate, so the host
// must be safe to call repeatedly from the SecOC receive task context.
using CmacCallbackFn = bool (*)(const uint8_t* key,
                                size_t key_len,
                                const uint8_t* message,
                                size_t message_len,
                                uint8_t* mac_out,
                                size_t mac_out_len,
                                void* user_context);

// Extract the highest `bits` bits of a full MAC byte string as an unsigned
// integer interpreted MSB-first (the truncated Authenticator is the leading
// bits of the MAC, e.g. AuthInfoTxLength = 24 -> first 3 bytes).
// `bits` must be in 1..64 and the MAC must contain at least `bits` bits.
inline bool topMacBitsToU64(const uint8_t* mac, size_t mac_len, unsigned bits, uint64_t& value) {
    if (mac == nullptr || bits == 0 || bits > 64) {
        return false;
    }
    if (mac_len < ((static_cast<size_t>(bits) + 7u) / 8u)) {
        return false;
    }
    value = 0;
    for (unsigned i = 0; i < bits; ++i) {
        uint8_t bit = static_cast<uint8_t>((mac[i >> 3] >> (7 - (i & 7))) & 1u);
        value = (value << 1) | bit;
    }
    return true;
}

} // namespace secoc
