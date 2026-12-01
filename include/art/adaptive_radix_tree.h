#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace art {

struct Entry {
    std::string key;
    std::uint64_t value = 0;
};

struct DebugStats {
    std::size_t node4 = 0;
    std::size_t node16 = 0;
    std::size_t node48 = 0;
    std::size_t node256 = 0;
    std::size_t leaves = 0;
    std::size_t terminal_slots = 0;
    std::size_t entries = 0;
    std::size_t retired_records = 0;
    std::uint64_t ebr_epoch = 0;
};

// Binary-safe adaptive radix tree. Keys may contain NUL bytes and one key may
// be a prefix of another. All public methods are thread-safe; read-only scans
// use optimistic version validation and retry from the root on conflict.
class AdaptiveRadixTree {
public:
    static constexpr std::size_t kNoLimit = static_cast<std::size_t>(-1);

    AdaptiveRadixTree();
    ~AdaptiveRadixTree();

    AdaptiveRadixTree(const AdaptiveRadixTree&) = delete;
    AdaptiveRadixTree& operator=(const AdaptiveRadixTree&) = delete;

    // Inserts key/value. Returns false when key already exists and leaves the
    // existing value unchanged.
    bool insert(std::string_view key, std::uint64_t value);

    // Inserts or replaces the value for key.
    bool upsert(std::string_view key, std::uint64_t value);

    // Convenience alias for upsert.
    bool put(std::string_view key, std::uint64_t value) {
        return upsert(key, value);
    }

    // Point lookup.
    bool get(std::string_view key, std::uint64_t& value) const;

    // Removes key. Returns true if an entry was removed.
    bool erase(std::string_view key);

    // Convenience alias for erase.
    bool remove(std::string_view key) {
        return erase(key);
    }

    // Removes every entry. Not intended to run concurrently with other calls.
    void clear();

    std::size_t size() const noexcept;
    bool empty() const noexcept;

    // Lexicographically ordered entries whose key starts with prefix.
    std::vector<Entry> prefix_scan(std::string_view prefix,
                                   std::size_t limit = kNoLimit) const;

    // Convenience alias for prefix_scan.
    std::vector<Entry> scan(std::string_view prefix,
                            std::size_t limit = kNoLimit) const {
        return prefix_scan(prefix, limit);
    }

    // Lexicographically ordered entries in [lower, upper).
    std::vector<Entry> range_scan(std::string_view lower,
                                   std::string_view upper,
                                   std::size_t limit = kNoLimit) const;

    std::vector<Entry> all(std::size_t limit = kNoLimit) const;

    DebugStats debug_stats() const;

private:
    struct Impl;
    Impl* impl_;
};

} // namespace art
