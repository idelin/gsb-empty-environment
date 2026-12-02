#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "mcbin/protocol.h"

namespace mcbin {

// Injectable virtual clock so TTL behaviour is fully testable.
class VirtualClock {
public:
    virtual ~VirtualClock() = default;
    virtual uint64_t now_seconds() const = 0;
};

class SystemClock final : public VirtualClock {
public:
    uint64_t now_seconds() const override;
};

// Deterministic clock: tests advance time manually.
class ManualClock final : public VirtualClock {
public:
    explicit ManualClock(uint64_t start = 0) : now_(start) {}
    uint64_t now_seconds() const override { return now_; }
    void set(uint64_t t) { now_ = t; }
    void advance(uint64_t delta) { now_ += delta; }

private:
    uint64_t now_;
};

enum class StoreError {
    Ok,
    NotFound,
    Exists,
    CasMismatch,
    NotStored,
    NonNumeric,
    InvalidArguments,
};

enum class Mutation {
    Set,
    Add,
    Replace,
    Append,
    Prepend,
};

// Read view of a stored item. Views reference engine memory and must be
// consumed before any other mutating call on the store.
struct ItemView {
    std::string_view key;
    std::string_view value;
    uint32_t flags = 0;
    uint64_t cas = 0;
    uint64_t expire_at = 0; // 0 == never expires
};

// Thread-safe in-memory cache with monotonically increasing 64-bit CAS
// version numbers and virtual-clock-driven TTL expiration.
class Store {
public:
    explicit Store(VirtualClock& clock);

    // Resolve a wire TTL per memcached rules: values below the 30-day
    // threshold are relative seconds, values at/above it are absolute Unix
    // timestamps. Zero means "never expire".
    uint64_t resolve_expiry(uint32_t ttl) const;

    // Fetch a live item; expired entries are evicted and report NotFound.
    StoreError get(std::string_view key, ItemView& out);

    // Fetch and extend TTL in one operation (GAT semantics).
    StoreError get_and_touch(std::string_view key, uint32_t ttl, ItemView& out);

    // Store mutation. On success `out_cas` receives the freshly minted CAS.
    // expected_cas == 0 means "no CAS check".
    StoreError mutate(Mutation kind, std::string_view key, std::string_view value,
                      uint32_t flags, uint32_t ttl, uint64_t expected_cas,
                      uint64_t& out_cas);

    StoreError remove(std::string_view key, uint64_t expected_cas);

    // Arithmetic on decimal counter values. Decrement clamps at zero;
    // increment overflow is rejected with InvalidArguments.
    StoreError arithmetic(std::string_view key, bool increment, uint64_t delta,
                          uint64_t initial, uint32_t initial_ttl,
                          uint64_t expected_cas, uint64_t& out_value,
                          uint64_t& out_cas);

    StoreError touch(std::string_view key, uint32_t ttl, uint64_t& out_cas);

    void flush_all();

    std::size_t size();

private:
    struct Entry {
        std::string value;
        uint32_t flags = 0;
        uint64_t cas = 0;
        uint64_t expire_at = 0;
    };

    uint64_t mint_cas_locked();
    bool is_live_locked(const Entry& entry) const;
    StoreError mutate_locked(Mutation kind, std::string_view key,
                             std::string_view value, uint32_t flags,
                             uint64_t expire_at, uint64_t expected_cas,
                             uint64_t& out_cas);

    VirtualClock& clock_;
    std::unordered_map<std::string, Entry> entries_;
    std::mutex mutex_;
    uint64_t next_cas_ = 1;
};

} // namespace mcbin
