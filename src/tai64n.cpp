#include "wg/tai64n.hpp"

#include <chrono>
#include <cstring>

namespace wg {

Tai64n tai64n_from_unix(std::uint64_t seconds, std::uint32_t nanoseconds) {
    Tai64n timestamp{};
    const std::uint64_t label = 0x400000000000000AULL + seconds;
    for (unsigned i = 0; i < 8; ++i) {
        timestamp[i] =
            static_cast<std::uint8_t>((label >> (8U * (7U - i))) & 0xFFU);
    }
    for (unsigned i = 0; i < 4; ++i) {
        timestamp[8U + i] = static_cast<std::uint8_t>(
            (nanoseconds >> (8U * (3U - i))) & 0xFFU);
    }
    return timestamp;
}

Tai64n tai64n_now() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto seconds =
        std::chrono::duration_cast<std::chrono::seconds>(now);
    const auto nanoseconds =
        std::chrono::duration_cast<std::chrono::nanoseconds>(now - seconds);
    return tai64n_from_unix(static_cast<std::uint64_t>(seconds.count()),
                            static_cast<std::uint32_t>(nanoseconds.count()));
}

int compare_tai64n(const Tai64n& left, const Tai64n& right) noexcept {
    const int result = std::memcmp(left.data(), right.data(), left.size());
    if (result < 0) {
        return -1;
    }
    if (result > 0) {
        return 1;
    }
    return 0;
}

bool Tai64nReplayCache::check_and_update(const Key& static_public,
                                         const Tai64n& timestamp) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = latest_.find(static_public);
    if (found == latest_.end()) {
        latest_.emplace(static_public, timestamp);
        return true;
    }
    if (compare_tai64n(timestamp, found->second) <= 0) {
        return false;
    }
    found->second = timestamp;
    return true;
}

void Tai64nReplayCache::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    latest_.clear();
}

}  // namespace wg
