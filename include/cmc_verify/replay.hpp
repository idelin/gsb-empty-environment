#pragma once

#include "cmc_verify/common.hpp"

#include <cstdint>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace cmc_verify {

// Composite one-time key (canonical transactionId INTEGER content,
// senderNonce OCTET STRING content).
struct ReplayKey {
  Bytes transactionId;
  Bytes senderNonce;

  bool operator==(const ReplayKey& other) const {
    return transactionId == other.transactionId && senderNonce == other.senderNonce;
  }
};

struct ReplayKeyHash {
  std::size_t operator()(const ReplayKey& key) const noexcept {
    std::size_t h = key.transactionId.size();
    for (Byte b : key.transactionId) {
      h ^= static_cast<std::size_t>(b) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    }
    h ^= key.senderNonce.size() * 0x9e3779b97f4a7c15ULL;
    for (Byte b : key.senderNonce) {
      h ^= static_cast<std::size_t>(b) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    }
    return h;
  }
};

// Thread-safe one-time replay table keyed by (transactionId, senderNonce).
// Entries live for the lifetime of the table unless an optional TTL (in
// milliseconds, evaluated against an injectable clock value) is supplied.
//
// Usage pattern: verify all cryptographic controls first, then call
// checkAndRecord(); a false return means the key was already consumed and the
// request must be rejected as a replay.
class ReplayTable {
 public:
  ReplayTable() = default;

  // Atomically tests and records the key. Returns true when newly recorded
  // (first sight), false when the key is a replay.
  bool checkAndRecord(const ReplayKey& key);
  bool checkAndRecord(const Bytes& transactionIdCanonical, ByteSpan senderNonce);

  // TTL variant. nowMillis is a monotonic-ish clock supplied by the caller;
  // ttlMillis == 0 means entries never expire. Expired entries are lazily
  // pruned before the lookup.
  bool checkAndRecord(const ReplayKey& key, std::int64_t nowMillis,
                       std::int64_t ttlMillis);

  bool contains(const ReplayKey& key) const;
  std::size_t size() const;
  void clear();

 private:
  mutable std::mutex mutex_;
  // value = expiry timestamp in milliseconds; 0 means "never expires".
  std::unordered_map<ReplayKey, std::int64_t, ReplayKeyHash> seen_;
};

}  // namespace cmc_verify
