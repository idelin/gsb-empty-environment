#include "gsb/auth/replay_cache.hpp"

#include <algorithm>
#include <cstring>

#include "gsb/auth/sha256.hpp"

namespace gsb::auth {

ReplayCache::ReplayCache(std::size_t capacity) : capacity_(capacity == 0 ? 1 : capacity) {}

void ReplayCache::prune(std::uint64_t now_ms) {
  entries_.erase(
      std::remove_if(entries_.begin(), entries_.end(),
                     [now_ms](const Entry& entry) { return entry.expires_at_ms <= now_ms; }),
      entries_.end());
}

bool ReplayCache::checkAndInsert(const Nonce& nonce, std::uint64_t now_ms,
                                std::uint64_t ttl_ms) {
  prune(now_ms);
  for (const Entry& entry : entries_) {
    if (std::memcmp(entry.nonce.data(), nonce.data(), kNonceSize) == 0) {
      return false;  // duplicate, still within its validity window
    }
  }
  insert(nonce, now_ms + ttl_ms);
  return true;
}

void ReplayCache::insert(const Nonce& nonce, std::uint64_t expires_at_ms) {
  for (const Entry& entry : entries_) {
    if (std::memcmp(entry.nonce.data(), nonce.data(), kNonceSize) == 0) {
      return;  // already tracked
    }
  }
  if (entries_.size() >= capacity_) {
    entries_.pop_front();  // FIFO eviction of the oldest challenge
  }
  entries_.push_back(Entry{nonce, expires_at_ms});
}

ReflectionLedger::ReflectionLedger(std::size_t capacity)
    : capacity_(capacity == 0 ? 1 : capacity) {}

void ReflectionLedger::remember(ByteSpan frame_bytes) {
  const auto digest = Sha256::hash(frame_bytes);
  for (const auto& existing : hashes_) {
    if (std::memcmp(existing.data(), digest.data(), 32) == 0) {
      return;
    }
  }
  if (hashes_.size() >= capacity_) {
    hashes_.pop_front();
  }
  hashes_.push_back(digest);
}

bool ReflectionLedger::contains(ByteSpan frame_bytes) const {
  const auto digest = Sha256::hash(frame_bytes);
  for (const auto& existing : hashes_) {
    if (std::memcmp(existing.data(), digest.data(), 32) == 0) {
      return true;
    }
  }
  return false;
}

}  // namespace gsb::auth
