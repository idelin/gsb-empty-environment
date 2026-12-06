#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <vector>

#include "shim6/address.hpp"
#include "shim6/codec.hpp"
#include "shim6/error.hpp"
#include "shim6/random.hpp"
#include "shim6/sha256.hpp"

namespace shim6 {

struct ValidatorClaims {
    std::uint32_t key_id = 0;
    std::uint64_t issued_at = 0;
    Ipv6Address initiator_ulid;
    Ipv6Address responder_ulid;
    std::uint64_t initiator_tag = 0;
    std::uint64_t responder_tag = 0;
    std::uint32_t initiator_nonce = 0;
    std::uint32_t responder_nonce = 0;

    Bytes canonicalBytes() const;
    bool sameBinding(const ValidatorClaims& other) const;
};

struct ValidatorToken : public ValidatorClaims {
    static constexpr std::uint8_t kVersion = 1;
    static constexpr std::size_t kEncodedSize = 101;

    std::uint8_t version = kVersion;
    Sha256Digest mac{};

    Bytes encode() const;
    static Result<ValidatorToken> decode(const Bytes& wire);
    ValidatorClaims claims() const;
};

struct ValidatorPolicy {
    std::uint64_t lifetime_seconds = 120;
    std::uint64_t clock_skew_seconds = 5;
    std::size_t replay_cache_capacity = 4096;
};

struct ValidatorKeyEntry {
    std::uint32_t id = 0;
    Bytes secret;
    std::uint64_t expires_at = std::numeric_limits<std::uint64_t>::max();
};

class ValidatorKeyRing {
public:
    ValidatorKeyRing(Bytes active_secret, std::uint32_t active_id);

    void rotate(Bytes new_secret, std::uint32_t new_id, std::uint64_t now_seconds,
                std::uint64_t overlap_seconds = 300);

    const ValidatorKeyEntry* find(std::uint32_t id, std::uint64_t now_seconds) const;
    const ValidatorKeyEntry& active() const;
    std::uint32_t activeId() const { return active_id_; }
    std::size_t size() const { return keys_.size(); }
    const std::vector<ValidatorKeyEntry>& keys() const { return keys_; }

private:
    std::vector<ValidatorKeyEntry> keys_;
    std::uint32_t active_id_;
};

class ValidatorAuthority {
public:
    ValidatorAuthority(Bytes active_secret, std::uint32_t active_id, Clock& clock,
                       ValidatorPolicy policy = {});

    ValidatorToken issue(const ValidatorClaims& claims) const;
    Status authenticate(const ValidatorToken& token) const;
    Status rememberReplay(const ValidatorToken& token);

    void rotate(Bytes new_secret, std::uint32_t new_id, std::uint64_t overlap_seconds = 300);

    std::uint32_t activeKeyId() const { return key_ring_.activeId(); }
    const ValidatorKeyRing& keyRing() const { return key_ring_; }
    std::size_t replayCacheSize() const { return replay_expiry_.size(); }
    const ValidatorPolicy& policy() const { return policy_; }

private:
    ValidatorKeyRing key_ring_;
    Clock& clock_;
    ValidatorPolicy policy_;
    std::map<Bytes, std::uint64_t> replay_expiry_;
};

Sha256Digest computeValidatorMac(const Bytes& key, const ValidatorClaims& claims);

} // namespace shim6
