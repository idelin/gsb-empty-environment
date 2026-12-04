#include "acme/nonce_pool.hpp"

namespace acme {

NoncePool::NoncePool(Clock& clock, RandomBytes rng, NonceConfig config)
    : clock_(clock), rng_(std::move(rng)), config_(config) {
  if (!rng_) rng_ = defaultRandomBytes();
  if (config_.ttlSeconds <= 0) config_.ttlSeconds = 600;
}

std::string NoncePool::issue() {
  std::lock_guard<std::mutex> lock(mutex_);
  const int64_t now = clock_.nowSeconds();

  // Bound memory: drop expired entries first, then evict the oldest active
  // entry if the hard cap is still reached.
  purgeExpiredLocked(now);
  while (active_.size() >= config_.maxActive) {
    auto oldest = active_.begin();
    for (auto it = active_.begin(); it != active_.end(); ++it) {
      if (it->second < oldest->second) oldest = it;
    }
    active_.erase(oldest);
  }

  for (int attempt = 0; attempt < 8; ++attempt) {
    std::string token = randomBase64UrlToken(16, rng_);
    if (active_.find(token) != active_.end() ||
        consumed_.find(token) != consumed_.end()) {
      continue;  // astronomically unlikely collision; retry
    }
    active_.emplace(token, now + config_.ttlSeconds);
    return token;
  }
  // Extremely unlikely fallback: widen the token.
  std::string token = randomBase64UrlToken(32, rng_);
  active_.emplace(token, now + config_.ttlSeconds);
  return token;
}

Status NoncePool::consume(const std::string& token) {
  if (token.empty()) {
    return Status::fail(Err::NonceMissing, "nonce token is empty");
  }

  std::lock_guard<std::mutex> lock(mutex_);
  const int64_t now = clock_.nowSeconds();

  auto active = active_.find(token);
  if (active != active_.end()) {
    if (now >= active->second) {
      active_.erase(active);
      // Expired nonces are not replayable; drop any stale tombstone too.
      consumed_.erase(token);
      return Status::fail(Err::NonceExpired, "nonce expired before consumption");
    }
    int64_t expiry = active->second;
    active_.erase(active);
    // Tombstone lives at least as long as the original validity window so a
    // replay inside the window is unambiguously classified as replay.
    consumed_[token] = expiry;
    if (consumed_.size() > config_.maxTombstones) {
      auto oldest = consumed_.begin();
      for (auto it = consumed_.begin(); it != consumed_.end(); ++it) {
        if (it->second < oldest->second) oldest = it;
      }
      consumed_.erase(oldest);
    }
    return Status::success();
  }

  auto tombstone = consumed_.find(token);
  if (tombstone != consumed_.end()) {
    if (now < tombstone->second) {
      return Status::fail(Err::NonceReplay, "nonce was already consumed");
    }
    consumed_.erase(tombstone);
    return Status::fail(Err::NonceExpired, "consumed nonce tombstone expired");
  }

  return Status::fail(Err::NonceUnknown, "nonce was never issued by this pool");
}

size_t NoncePool::purgeExpired() {
  std::lock_guard<std::mutex> lock(mutex_);
  const int64_t now = clock_.nowSeconds();
  return purgeExpiredLocked(now);
}

size_t NoncePool::purgeExpiredLocked(int64_t now) {
  size_t removed = 0;
  for (auto it = active_.begin(); it != active_.end();) {
    if (now >= it->second) {
      it = active_.erase(it);
      ++removed;
    } else {
      ++it;
    }
  }
  for (auto it = consumed_.begin(); it != consumed_.end();) {
    if (now >= it->second) {
      it = consumed_.erase(it);
      ++removed;
    } else {
      ++it;
    }
  }
  return removed;
}

size_t NoncePool::activeSize() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return active_.size();
}

size_t NoncePool::tombstoneSize() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return consumed_.size();
}

}  // namespace acme
