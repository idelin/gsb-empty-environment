#pragma once

#include "acme/clock.hpp"
#include "acme/codec.hpp"
#include "acme/result.hpp"

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

namespace acme {

struct NonceConfig {
  int64_t ttlSeconds = 600;       // issued nonce lifetime
  size_t maxActive = 100'000;    // bound on live entries
  size_t maxTombstones = 200'000;
};

// Built-in one-time Replay-Nonce pool.
//
//  * issue() mints an unpredictable base64url token and stores its expiry.
//  * consume() accepts a token exactly once while it is unexpired, removes it
//    from the active set and keeps a short-lived tombstone so a reused token
//    is reported as NonceReplay rather than NonceUnknown.
//  * Any token never issued (or whose tombstone expired) is NonceUnknown,
//    which covers forged/spoofed nonces.
//
// The pool is internally synchronized; the gateway may call it while holding
// its own state lock (lock ordering: gateway -> nonce pool).
class NoncePool {
public:
  NoncePool(Clock& clock, RandomBytes rng, NonceConfig config = {});

  // Mint and register a fresh nonce; returned string goes in Replay-Nonce.
  std::string issue();

  // Consume a request nonce. On success the token is burnt.
  Status consume(const std::string& token);

  // Remove expired active entries and tombstones; returns removed count.
  size_t purgeExpired();

  size_t activeSize() const;
  size_t tombstoneSize() const;
  const NonceConfig& config() const { return config_; }

private:
  struct Entry {
    int64_t expiresAt = 0;
  };

  Clock& clock_;
  RandomBytes rng_;
  NonceConfig config_;
  mutable std::mutex mutex_;
  std::unordered_map<std::string, int64_t> active_;   // token -> expiry
  std::unordered_map<std::string, int64_t> consumed_; // token -> tombstone expiry

  size_t purgeExpiredLocked(int64_t now);
};

}  // namespace acme
