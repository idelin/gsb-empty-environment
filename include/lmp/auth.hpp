// Integrity authentication for the custom LMP Class-250 object.
//
// The authenticated bytes are the whole LMP message (LMP Length bytes) with
// the 32-byte HMAC digest field inside the AUTH object zeroed first. This is
// the canonical "digest area cleared before MAC computation" construction.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "lmp/sha256.hpp"
#include "lmp/wire.hpp"

namespace lmp {

struct AuthKey {
    uint32_t key_id = 0;
    std::vector<uint8_t> secret;
};

// Holds symmetric HMAC keys indexed by the AUTH object Key ID.
class AuthKeyStore {
public:
    void addKey(uint32_t key_id, const uint8_t* secret, std::size_t secret_len);
    void addKey(uint32_t key_id, const std::vector<uint8_t>& secret);
    void addKey(uint32_t key_id, const std::string& secret);

    const std::vector<uint8_t>* findKey(uint32_t key_id) const;
    bool hasKey(uint32_t key_id) const;

    // Verify an already parsed message. Returns false for unknown Key ID,
    // missing AUTH object, or any digest mismatch (constant-time compare).
    bool verify(const uint8_t* packet, std::size_t packet_len,
                const wire::ParsedMessage& message) const;
    bool verify(const std::vector<uint8_t>& packet,
                const wire::ParsedMessage& message) const;

    // Compute the canonical digest for `message` (digest area zeroed) and
    // write it into the packet's AUTH object. The packet must already contain
    // an AUTH placeholder carrying the selected Key ID.
    void sign(std::vector<uint8_t>& packet, uint32_t key_id) const;

    // Compute the digest that would be placed in the AUTH object at
    // `digest_offset` (the digest area is cleared in a working copy first).
    Sha256Digest computeDigest(const uint8_t* packet, std::size_t packet_len,
                              std::size_t digest_offset,
                              const std::vector<uint8_t>& secret) const;

private:
    std::vector<AuthKey> keys_;
};

} // namespace lmp
