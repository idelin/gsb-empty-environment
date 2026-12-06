#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>

#include "gsb/auth/bytes.hpp"
#include "gsb/auth/frames.hpp"

namespace gsb::auth {

// Bounded TTL cache of recently seen 16-byte nonces. Used to reject replayed
// challenges. Expired entries are purged on insertion; the container is
// bounded with FIFO eviction so embedded memory use is deterministic.
class ReplayCache {
public:
  explicit ReplayCache(std::size_t capacity = 256);

  // Inserts `nonce` with expiry now_ms + ttl_ms. Returns false (and does not
  // refresh) when the same nonce is already present and unexpired.
  bool checkAndInsert(const Nonce& nonce, std::uint64_t now_ms, std::uint64_t ttl_ms);

  // Inserts a nonce unconditionally (e.g. a consumed session nonce pair).
  void insert(const Nonce& nonce, std::uint64_t expires_at_ms);

  void prune(std::uint64_t now_ms);
  std::size_t size() const noexcept { return entries_.size(); }
  void clear() { entries_.clear(); }

private:
  struct Entry {
    Nonce nonce{};
    std::uint64_t expires_at_ms = 0;
  };

  std::deque<Entry> entries_;
  std::size_t capacity_;
};

// Bounded ledger of SHA-256 hashes of frames this peer itself emitted. An
// incoming frame whose exact bytes hash to a ledger entry is a reflected copy
// of this peer's own ciphertext block and is rejected as a reflection attack.
class ReflectionLedger {
public:
  explicit ReflectionLedger(std::size_t capacity = 32);

  void remember(ByteSpan frame_bytes);
  bool contains(ByteSpan frame_bytes) const;
  std::size_t size() const noexcept { return hashes_.size(); }
  void clear() { hashes_.clear(); }

private:
  std::deque<std::array<std::uint8_t, 32>> hashes_;
  std::size_t capacity_;
};

}  // namespace gsb::auth
