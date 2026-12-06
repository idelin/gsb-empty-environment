#pragma once

#include <cstdint>

#include "s2/error.hpp"

namespace s2 {

enum class SecurityLevel : std::uint8_t {
    Unauthenticated = 0,
    Authenticated = 1,
    AccessControl = 2
};

constexpr int securityLevelRank(SecurityLevel level) {
    return static_cast<int>(level);
}

constexpr std::uint8_t securityKeyMask(SecurityLevel level) {
    return static_cast<std::uint8_t>(1U << static_cast<unsigned>(level));
}

S2Status securityLevelFromKeyMask(std::uint8_t key_mask, SecurityLevel* level);

const char* securityLevelName(SecurityLevel level);

class SequenceWindow8 {
public:
    struct Snapshot {
        bool initialized = false;
        std::uint8_t newest = 0;
        std::uint32_t bitmap = 0;
    };

    explicit SequenceWindow8(std::uint8_t window_size = 32)
        : window_size_(window_size == 0 ? 1 : window_size) {}

    bool accept(std::uint8_t sequence);
    bool contains(std::uint8_t sequence) const;
    void reset(std::uint8_t next_sequence = 0);

    Snapshot snapshot() const { return snapshot_; }
    void restore(const Snapshot& snapshot) { snapshot_ = snapshot; }

    bool initialized() const { return snapshot_.initialized; }
    std::uint8_t newest() const { return snapshot_.newest; }
    std::uint32_t bitmap() const { return snapshot_.bitmap; }
    std::uint8_t windowSize() const { return window_size_; }

private:
    std::uint8_t window_size_;
    Snapshot snapshot_{};
};

}  // namespace s2
