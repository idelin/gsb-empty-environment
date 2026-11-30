#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace rdma_sim {

inline constexpr std::size_t kPageShift = 12U;
inline constexpr std::size_t kPageSize = std::size_t{1} << kPageShift;
inline constexpr std::size_t kPageMask = kPageSize - 1U;

enum class MrMode : std::uint8_t {
    kPinned = 0,
    kOdp = 1,
};

namespace Access {
inline constexpr std::uint32_t kLocalWrite = 1U << 0;
inline constexpr std::uint32_t kRemoteRead = 1U << 1;
inline constexpr std::uint32_t kRemoteWrite = 1U << 2;
}  // namespace Access

enum class AdviseFlag : std::uint32_t {
    kPrefetch = 1U << 0,
};

inline AdviseFlag operator|(AdviseFlag lhs, AdviseFlag rhs) {
    return static_cast<AdviseFlag>(static_cast<std::uint32_t>(lhs) |
                                   static_cast<std::uint32_t>(rhs));
}

inline AdviseFlag operator&(AdviseFlag lhs, AdviseFlag rhs) {
    return static_cast<AdviseFlag>(static_cast<std::uint32_t>(lhs) &
                                   static_cast<std::uint32_t>(rhs));
}

enum class DmaOp : std::uint8_t {
    kRead = 0,
    kWrite = 1,
};

enum class SimStatus : std::uint8_t {
    kSuccess = 0,
    kInvalidKey,
    kOutOfRange,
    kPermissionDenied,
    kUnmapped,
    kNoResources,
    kInvalidArgument,
    kFaultRetryExhausted,
};

inline const char* status_name(SimStatus status) {
    switch (status) {
        case SimStatus::kSuccess:
            return "SUCCESS";
        case SimStatus::kInvalidKey:
            return "INVALID_KEY";
        case SimStatus::kOutOfRange:
            return "OUT_OF_RANGE";
        case SimStatus::kPermissionDenied:
            return "PERMISSION_DENIED";
        case SimStatus::kUnmapped:
            return "UNMAPPED";
        case SimStatus::kNoResources:
            return "NO_RESOURCES";
        case SimStatus::kInvalidArgument:
            return "INVALID_ARGUMENT";
        case SimStatus::kFaultRetryExhausted:
            return "FAULT_RETRY_EXHAUSTED";
    }
    return "UNKNOWN";
}

template <typename T>
struct Result {
    SimStatus status{SimStatus::kInvalidArgument};
    T value{};

    constexpr bool ok() const noexcept { return status == SimStatus::kSuccess; }
};

struct Sge {
    std::uint64_t addr{0};
    std::uint32_t length{0};
    std::uint32_t lkey{0};
};

struct MrDesc {
    std::uint32_t lkey{0};
    std::uint32_t rkey{0};
    std::uint64_t start{0};
    std::uint64_t length{0};
    std::uint32_t access{0};
    MrMode mode{MrMode::kPinned};
};

struct Wqe {
    std::uint64_t wr_id{0};
    std::vector<Sge> sgl{};
};

enum class SimEvent : std::uint8_t {
    kSrqLimitReached = 0,
};

struct EventMsg {
    SimEvent type{SimEvent::kSrqLimitReached};
    std::uint32_t srq_num{0};
};

struct DeviceStats {
    std::uint64_t page_faults{0};
    std::uint64_t fault_retries{0};
    std::uint64_t dma_completed{0};
    std::uint64_t stale_stomps{0};
    std::uint64_t prefetches{0};
};

}  // namespace rdma_sim
