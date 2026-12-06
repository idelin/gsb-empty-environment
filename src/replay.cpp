#include "cmc_verify/replay.hpp"

namespace cmc_verify {

bool ReplayTable::checkAndRecord(const ReplayKey& key) {
  return checkAndRecord(key, 0, 0);
}

bool ReplayTable::checkAndRecord(const Bytes& transactionIdCanonical,
                                ByteSpan senderNonce) {
  ReplayKey key{transactionIdCanonical,
                Bytes(senderNonce.begin(), senderNonce.end())};
  return checkAndRecord(key);
}

bool ReplayTable::checkAndRecord(const ReplayKey& key, std::int64_t nowMillis,
                                 std::int64_t ttlMillis) {
  std::lock_guard<std::mutex> lock(mutex_);

  if (ttlMillis > 0) {
    for (auto it = seen_.begin(); it != seen_.end();) {
      if (it->second != 0 && it->second <= nowMillis) {
        it = seen_.erase(it);
      } else {
        ++it;
      }
    }
  }

  auto found = seen_.find(key);
  if (found != seen_.end()) return false;

  const std::int64_t expiry = (ttlMillis > 0) ? nowMillis + ttlMillis : 0;
  seen_.emplace(key, expiry);
  return true;
}

bool ReplayTable::contains(const ReplayKey& key) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return seen_.find(key) != seen_.end();
}

std::size_t ReplayTable::size() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return seen_.size();
}

void ReplayTable::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  seen_.clear();
}

}  // namespace cmc_verify
