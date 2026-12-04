#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace wapi {

using Bytes = std::vector<uint8_t>;

inline constexpr std::size_t kSm4BlockSize = 16;
inline constexpr std::size_t kSm4KeySize = 16;
inline constexpr std::size_t kPnSize = 16;
inline constexpr std::size_t kMicSize = 16;

enum class WaiType : uint8_t {
    kUnicast = 1,
    kMulticast = 2,
};

enum class WaiSubtype : uint8_t {
    kAuthActivation = 1,
    kAccessAuthRequest = 2,
    kAccessAuthResponse = 3,
    kUnicastKeyNegotiation = 4,
    kMulticastKeyAnnouncement = 5,
};

enum class Status {
    kOk = 0,
    kInvalidArgument,
    kShortBuffer,
    kBadVersion,
    kBadReserved,
    kBadLength,
    kUnknownType,
    kUnknownSubtype,
    kBadSequence,
    kBadFragment,
    kOverlapFragment,
    kOutOfOrderFragment,
    kIllegalStateTransition,
    kBindingMismatch,
    kReplay,
    kParityViolation,
    kPnRollback,
    kUnknownKey,
    kBadMic,
    kUnsupported,
};

const char* statusString(Status s) noexcept;

}  // namespace wapi
