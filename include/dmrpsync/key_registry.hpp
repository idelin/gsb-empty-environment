#pragma once

#include <cstddef>
#include <cstdint>
#include <map>

#include "dmrpsync/common.hpp"

namespace dmrpsync {

// Provisioned Key ID -> AES-256 key table. The base-station host loads the
// operator key set out-of-band; a PI Header referencing an unregistered Key
// ID is rejected before any keystream is generated.
class KeyRegistry {
public:
    // Register a 32-byte AES-256 key for `keyId`. Replaces an existing entry.
    Status registerKey(uint16_t keyId, const uint8_t* key, size_t length);

    // Convenience overload for a 32-byte byte container.
    Status registerKey(uint16_t keyId, const Bytes& key);

    bool has(uint16_t keyId) const;
    size_t size() const;
    void clear();

    // Returns nullptr when the Key ID is unknown.
    const Bytes* find(uint16_t keyId) const;

private:
    std::map<uint16_t, Bytes> keys_;
};

} // namespace dmrpsync
