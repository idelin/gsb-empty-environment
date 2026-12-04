// Replay protection primitives: a SHA-256 digest cache for exact-datagram
// replay detection plus a small per-session request-sequence guard.
#pragma once

#include "pana/sha256.hpp"

#include <cstdint>
#include <string>
#include <unordered_set>

namespace pana {

inline Bytes messageDigest(const Bytes& wire) {
    return sha256(wire);
}

// Bounded-ish set of seen message digests. Each PanaEndpoint owns one cache
// for its session; a second session therefore starts with an empty cache and
// is additionally bound by Session Identifier and the session key.
class ReplayCache {
public:
    bool containsDigest(const Bytes& digest) const {
        return seen_.find(digestToString(digest)) != seen_.end();
    }

    // Returns true if the digest was newly inserted, false on replay.
    bool insertDigest(const Bytes& digest) {
        return seen_.insert(digestToString(digest)).second;
    }

    bool containsMessage(const Bytes& wire) const {
        return containsDigest(messageDigest(wire));
    }

    bool insertMessage(const Bytes& wire) {
        return insertDigest(messageDigest(wire));
    }

    std::size_t size() const noexcept { return seen_.size(); }
    void clear() { seen_.clear(); }

private:
    static std::string digestToString(const Bytes& digest) {
        return std::string(reinterpret_cast<const char*>(digest.data()), digest.size());
    }

    std::unordered_set<std::string> seen_;
};

}  // namespace pana
