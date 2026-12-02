#include "mcbin/store.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>

namespace mcbin {

namespace {

// Parse an unsigned 64-bit decimal integer the way memcached treats counter
// values: no sign, no leading/trailing whitespace, no overflow.
bool parse_counter(std::string_view text, uint64_t& out) {
    if (text.empty() || text.size() > 20) return false;
    uint64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        uint64_t digit = static_cast<uint64_t>(c - '0');
        if (value > (std::numeric_limits<uint64_t>::max() - digit) / 10) {
            return false;
        }
        value = value * 10 + digit;
    }
    out = value;
    return true;
}

} // namespace

uint64_t SystemClock::now_seconds() const {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

Store::Store(VirtualClock& clock) : clock_(clock) {}

uint64_t Store::mint_cas_locked() {
    uint64_t cas = next_cas_++;
    if (next_cas_ == 0) {
        next_cas_ = 1; // keep CAS values strictly non-zero
    }
    return cas;
}

uint64_t Store::resolve_expiry(uint32_t ttl) const {
    if (ttl == 0) return 0;
    const uint64_t now = clock_.now_seconds();
    if (ttl < kRelativeTtlThreshold) {
        return now + ttl;
    }
    return ttl; // absolute Unix timestamp
}

bool Store::is_live_locked(const Entry& entry) const {
    return entry.expire_at == 0 || entry.expire_at > clock_.now_seconds();
}

StoreError Store::get(std::string_view key, ItemView& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(std::string(key));
    if (it == entries_.end()) return StoreError::NotFound;
    if (!is_live_locked(it->second)) {
        entries_.erase(it);
        return StoreError::NotFound;
    }
    out.key = key;
    out.value = it->second.value;
    out.flags = it->second.flags;
    out.cas = it->second.cas;
    out.expire_at = it->second.expire_at;
    return StoreError::Ok;
}

StoreError Store::get_and_touch(std::string_view key, uint32_t ttl, ItemView& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(std::string(key));
    if (it == entries_.end()) return StoreError::NotFound;
    if (!is_live_locked(it->second)) {
        entries_.erase(it);
        return StoreError::NotFound;
    }
    it->second.expire_at = resolve_expiry(ttl);
    it->second.cas = mint_cas_locked();
    out.key = key;
    out.value = it->second.value;
    out.flags = it->second.flags;
    out.cas = it->second.cas;
    out.expire_at = it->second.expire_at;
    return StoreError::Ok;
}

StoreError Store::mutate_locked(Mutation kind, std::string_view key,
                                std::string_view value, uint32_t flags,
                                uint64_t expire_at, uint64_t expected_cas,
                                uint64_t& out_cas) {
    auto it = entries_.find(std::string(key));
    const bool exists = it != entries_.end() && is_live_locked(it->second);

    if (expected_cas != 0) {
        if (!exists) return StoreError::NotFound;
        if (it->second.cas != expected_cas) return StoreError::CasMismatch;
    }

    switch (kind) {
    case Mutation::Set:
        break;
    case Mutation::Add:
        if (exists) return StoreError::Exists;
        break;
    case Mutation::Replace:
        if (!exists) return StoreError::NotFound;
        break;
    case Mutation::Append:
        if (!exists) return StoreError::NotFound;
        break;
    case Mutation::Prepend:
        if (!exists) return StoreError::NotFound;
        break;
    }

    const uint64_t new_cas = mint_cas_locked();
    if (kind == Mutation::Append || kind == Mutation::Prepend) {
        // Append/Prepend preserve the stored flags and TTL.
        if (kind == Mutation::Append) {
            it->second.value.append(value);
        } else {
            it->second.value.insert(0, std::string(value));
        }
        it->second.cas = new_cas;
        out_cas = new_cas;
        return StoreError::Ok;
    }

    Entry entry;
    entry.value = std::string(value);
    entry.flags = flags;
    entry.cas = new_cas;
    entry.expire_at = expire_at;
    entries_[std::string(key)] = std::move(entry);
    out_cas = new_cas;
    return StoreError::Ok;
}

StoreError Store::mutate(Mutation kind, std::string_view key,
                         std::string_view value, uint32_t flags, uint32_t ttl,
                         uint64_t expected_cas, uint64_t& out_cas) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto stale = entries_.find(std::string(key));
    if (stale != entries_.end() && !is_live_locked(stale->second)) {
        entries_.erase(stale);
    }
    return mutate_locked(kind, key, value, flags, resolve_expiry(ttl),
                         expected_cas, out_cas);
}

StoreError Store::remove(std::string_view key, uint64_t expected_cas) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(std::string(key));
    if (it == entries_.end() || !is_live_locked(it->second)) {
        if (it != entries_.end()) entries_.erase(it);
        return StoreError::NotFound;
    }
    if (expected_cas != 0 && it->second.cas != expected_cas) {
        return StoreError::CasMismatch;
    }
    entries_.erase(it);
    return StoreError::Ok;
}

StoreError Store::arithmetic(std::string_view key, bool increment, uint64_t delta,
                             uint64_t initial, uint32_t initial_ttl,
                             uint64_t expected_cas, uint64_t& out_value,
                             uint64_t& out_cas) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(std::string(key));
    if (it == entries_.end() || !is_live_locked(it->second)) {
        if (it != entries_.end()) entries_.erase(it);
        // memcached binary semantics: create with initial value.
        Entry entry;
        entry.value = std::to_string(initial);
        entry.flags = 0;
        entry.cas = mint_cas_locked();
        entry.expire_at = resolve_expiry(initial_ttl);
        entries_[std::string(key)] = std::move(entry);
        out_value = initial;
        out_cas = entries_[std::string(key)].cas;
        return StoreError::Ok;
    }

    if (expected_cas != 0 && it->second.cas != expected_cas) {
        return StoreError::CasMismatch;
    }

    uint64_t current = 0;
    if (!parse_counter(it->second.value, current)) {
        return StoreError::NonNumeric;
    }

    uint64_t result = 0;
    if (increment) {
        if (current > std::numeric_limits<uint64_t>::max() - delta) {
            return StoreError::InvalidArguments; // increment overflow
        }
        result = current + delta;
    } else {
        result = current >= delta ? current - delta : 0; // decrement clamps at 0
    }

    it->second.value = std::to_string(result);
    it->second.cas = mint_cas_locked();
    out_value = result;
    out_cas = it->second.cas;
    return StoreError::Ok;
}

StoreError Store::touch(std::string_view key, uint32_t ttl, uint64_t& out_cas) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(std::string(key));
    if (it == entries_.end() || !is_live_locked(it->second)) {
        if (it != entries_.end()) entries_.erase(it);
        return StoreError::NotFound;
    }
    it->second.expire_at = resolve_expiry(ttl);
    it->second.cas = mint_cas_locked();
    out_cas = it->second.cas;
    return StoreError::Ok;
}

void Store::flush_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
}

std::size_t Store::size() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (!is_live_locked(it->second)) {
            it = entries_.erase(it);
        } else {
            ++it;
        }
    }
    return entries_.size();
}

} // namespace mcbin
