#include "emv/unpredictable_number.hpp"

#include <algorithm>
#include <limits>

namespace emv {

UnpredictableNumberStore::UnpredictableNumberStore(std::size_t capacity)
    : capacity_(std::max<std::size_t>(capacity, 1)) {}

bool UnpredictableNumberStore::key_from_bytes(const Bytes& value,
                                              std::uint32_t& key) {
    if (value.size() != 4) {
        return false;
    }
    key = (static_cast<std::uint32_t>(value[0]) << 24) |
          (static_cast<std::uint32_t>(value[1]) << 16) |
          (static_cast<std::uint32_t>(value[2]) << 8) |
          static_cast<std::uint32_t>(value[3]);
    return true;
}

UnpredictableNumberStore::Entry*
UnpredictableNumberStore::find(std::uint32_t key) noexcept {
    auto it = entries_.find(key);
    return it == entries_.end() ? nullptr : &it->second;
}

void UnpredictableNumberStore::purge_expired(std::uint64_t now_ms) noexcept {
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (now_ms >= it->second.expires_at_ms) {
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }

    std::deque<std::uint32_t> current;
    for (std::uint32_t key : order_) {
        if (entries_.count(key) != 0) {
            current.push_back(key);
        }
    }
    order_.swap(current);
}

void UnpredictableNumberStore::evict_oldest() noexcept {
    while (!order_.empty()) {
        const std::uint32_t key = order_.front();
        order_.pop_front();
        auto it = entries_.find(key);
        if (it != entries_.end()) {
            entries_.erase(it);
            return;
        }
    }
}

Status UnpredictableNumberStore::issue(const Bytes& value,
                                       std::uint64_t now_ms,
                                       std::uint64_t ttl_ms) {
    std::uint32_t key = 0;
    if (!key_from_bytes(value, key)) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "unpredictable number must be four bytes");
    }
    if (ttl_ms == 0) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "unpredictable number TTL must be positive");
    }

    std::lock_guard<std::mutex> lock(mutex_);
    purge_expired(now_ms);

    if (entries_.count(key) != 0) {
        return Status::failure(
            ErrorCode::UnpredictableNumberReplay,
            "this unpredictable number is already present in the store");
    }
    if (entries_.size() >= capacity_) {
        evict_oldest();
    }

    const std::uint64_t max = std::numeric_limits<std::uint64_t>::max();
    const std::uint64_t expires_at =
        ttl_ms > max - now_ms ? max : now_ms + ttl_ms;
    Entry entry;
    entry.value = key;
    entry.expires_at_ms = expires_at;
    entries_.emplace(key, entry);
    order_.push_back(key);
    return Status::success();
}

Status UnpredictableNumberStore::reserve(const Bytes& value,
                                         std::uint64_t now_ms) {
    std::uint32_t key = 0;
    if (!key_from_bytes(value, key)) {
        return Status::failure(ErrorCode::InvalidArgument,
                               "unpredictable number must be four bytes");
    }

    std::lock_guard<std::mutex> lock(mutex_);
    Entry* entry = find(key);
    if (entry == nullptr) {
        purge_expired(now_ms);
        return Status::failure(
            ErrorCode::UnpredictableNumberNotIssued,
            "unpredictable number was not issued by this terminal");
    }
    if (now_ms >= entry->expires_at_ms) {
        entries_.erase(key);
        purge_expired(now_ms);
        return Status::failure(
            ErrorCode::UnpredictableNumberExpired,
            "issued unpredictable number has expired");
    }
    if (entry->reserved || entry->consumed) {
        return Status::failure(
            ErrorCode::UnpredictableNumberReplay,
            "unpredictable number was already used or is in flight");
    }

    entry->reserved = true;
    return Status::success();
}

void UnpredictableNumberStore::commit(const Bytes& value) noexcept {
    std::uint32_t key = 0;
    if (!key_from_bytes(value, key)) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    Entry* entry = find(key);
    if (entry != nullptr && entry->reserved) {
        entry->reserved = false;
        entry->consumed = true;
    }
}

void UnpredictableNumberStore::rollback(const Bytes& value) noexcept {
    std::uint32_t key = 0;
    if (!key_from_bytes(value, key)) {
        return;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    Entry* entry = find(key);
    if (entry != nullptr && entry->reserved && !entry->consumed) {
        entry->reserved = false;
    }
}

std::size_t UnpredictableNumberStore::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

std::size_t UnpredictableNumberStore::capacity() const noexcept {
    return capacity_;
}

}  // namespace emv
