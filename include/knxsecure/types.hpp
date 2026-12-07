#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace knxsecure {

using Key = std::array<std::uint8_t, 16>;

constexpr std::size_t kAesBlockSize = 16;
constexpr std::size_t kSequenceBytes = 6;
constexpr std::uint64_t kMaxSequence = 0x0000FFFFFFFFFFFFULL;
constexpr std::uint16_t kSystemBroadcastAddress = 0x0000;

enum class DestinationType : std::uint8_t {
    Individual = 0,
    Group = 1,
};

enum class SecurityService : std::uint8_t {
    Data = 0,
    SyncRequest = 2,
    SyncResponse = 3,
};

}  // namespace knxsecure
