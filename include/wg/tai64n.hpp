#pragma once

#include "wg/common.hpp"

#include <map>
#include <mutex>

namespace wg {

Tai64n tai64n_from_unix(std::uint64_t seconds, std::uint32_t nanoseconds);
Tai64n tai64n_now();

int compare_tai64n(const Tai64n& left, const Tai64n& right) noexcept;

// A strictly increasing timestamp is required for each peer static public
// key. Equal timestamps are replays and are rejected.
class Tai64nReplayCache {
public:
    bool check_and_update(const Key& static_public, const Tai64n& timestamp);
    void clear();

private:
    std::mutex mutex_;
    std::map<Key, Tai64n> latest_;
};

}  // namespace wg
