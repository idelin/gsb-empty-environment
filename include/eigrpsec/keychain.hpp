// eigrpsec/keychain.hpp - Local key chain with per-key accept/send windows
// for multi-key rotation and time-bounded verification.
#pragma once

#include <cstdint>
#include <limits>
#include <vector>

namespace eigrpsec {

struct Key {
    uint32_t id = 0;
    std::vector<uint8_t> secret;

    // Accept-lifetime window used when verifying incoming packets.
    // Interval is half-open: [acceptFromMs, acceptUntilMs).
    int64_t acceptFromMs = 0;
    int64_t acceptUntilMs = std::numeric_limits<int64_t>::max();

    // Send-lifetime window used by the local signer (informational).
    int64_t sendFromMs = 0;
    int64_t sendUntilMs = std::numeric_limits<int64_t>::max();

    bool acceptsAt(uint64_t nowMs) const {
        const int64_t now = static_cast<int64_t>(nowMs);
        return now >= acceptFromMs && now < acceptUntilMs;
    }

    bool sendsAt(uint64_t nowMs) const {
        const int64_t now = static_cast<int64_t>(nowMs);
        return now >= sendFromMs && now < sendUntilMs;
    }
};

class KeyChain {
public:
    void addKey(Key key);
    std::size_t size() const { return keys_.size(); }

    // Exact Key ID lookup regardless of time window.
    const Key* find(uint32_t keyId) const;

    // Key ID lookup restricted to keys valid at nowMs. Returns nullptr when
    // the ID is unknown or every matching key is outside its window; use
    // find()/acceptsAt() to distinguish the two rejection causes.
    const Key* findAcceptable(uint32_t keyId, uint64_t nowMs) const;

    const std::vector<Key>& keys() const { return keys_; }

private:
    std::vector<Key> keys_;
};

} // namespace eigrpsec
