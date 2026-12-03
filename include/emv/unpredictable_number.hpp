#pragma once

#include "emv/types.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <unordered_map>

namespace emv {

class UnpredictableNumberStore {
public:
    explicit UnpredictableNumberStore(std::size_t capacity = 256);

    Status issue(const Bytes& value, std::uint64_t now_ms,
                 std::uint64_t ttl_ms);

    Status reserve(const Bytes& value, std::uint64_t now_ms);
    void commit(const Bytes& value) noexcept;
    void rollback(const Bytes& value) noexcept;

    std::size_t size() const;
    std::size_t capacity() const noexcept;

private:
    struct Entry {
        std::uint32_t value = 0;
        std::uint64_t expires_at_ms = 0;
        bool reserved = false;
        bool consumed = false;
    };

    static bool key_from_bytes(const Bytes& value, std::uint32_t& key);
    void purge_expired(std::uint64_t now_ms) noexcept;
    void evict_oldest() noexcept;
    Entry* find(std::uint32_t key) noexcept;

    std::size_t capacity_;
    std::unordered_map<std::uint32_t, Entry> entries_;
    std::deque<std::uint32_t> order_;
    mutable std::mutex mutex_;
};

}  // namespace emv
