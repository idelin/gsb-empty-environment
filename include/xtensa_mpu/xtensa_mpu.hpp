#ifndef XTENSA_MPU_XTENSA_MPU_HPP
#define XTENSA_MPU_XTENSA_MPU_HPP

#include <array>
#include <cstddef>
#include <cstdint>

namespace xtensa_mpu {

inline constexpr std::size_t kForegroundSegmentCount = 32;
inline constexpr std::size_t kBackgroundRegionCount = 16;
inline constexpr std::size_t kNoSegment = kForegroundSegmentCount;
inline constexpr std::uint64_t kAddressSpaceEnd = 0x1'0000'0000ull;

// Segment starts are 32-bit word aligned. A real Xtensa configuration may
// advertise a coarser MPU alignment; callers must pre-align their table.
inline constexpr std::uint32_t kSegmentStartAlignment = 4u;

inline constexpr std::uint8_t kAccessRightsMask = 0x0fu;
inline constexpr std::uint16_t kMemoryTypeMask = 0x01ffu;

enum class PrivilegeRing : std::uint8_t {
    Kernel = 0,
    User = 1,
};

enum class AccessKind : std::uint8_t {
    Read = 0,
    Write = 1,
    Execute = 2,
};

// A ring access mode occupies two bits in AR. Kernel permissions are stored
// in AR[1:0] and user permissions in AR[3:2].
enum class RingAccess : std::uint8_t {
    None = 0,
    Read = 1,
    ReadWrite = 2,
    ReadWriteExecute = 3,
};

constexpr std::uint8_t makeAccessRights(RingAccess kernel, RingAccess user) noexcept {
    return static_cast<std::uint8_t>((static_cast<std::uint8_t>(user) << 2u) |
                                     static_cast<std::uint8_t>(kernel));
}

constexpr RingAccess accessModeForRing(std::uint8_t access_rights,
                                       PrivilegeRing ring) noexcept {
    const auto shift = ring == PrivilegeRing::User ? 2u : 0u;
    return static_cast<RingAccess>((access_rights >> shift) & 0x03u);
}

struct SegmentDescriptor {
    std::uint32_t start_address = 0;
    bool valid = false;
    std::uint8_t access_rights = 0;
    std::uint16_t memory_type = 0;
};

struct SegmentSnapshot {
    std::uint32_t start_address = 0;
    bool valid = false;
    bool locked = false;
    std::uint8_t access_rights = 0;
    std::uint16_t memory_type = 0;
};

struct BackgroundRegion {
    std::uint32_t start_address = 0;
    std::uint32_t end_address = 0;
    std::uint8_t access_rights = 0;
    std::uint16_t memory_type = 0;
};

using BackgroundMap = std::array<BackgroundRegion, kBackgroundRegionCount>;

// The default background map covers the complete 32-bit address space with
// sixteen 256 MiB regions. Background memory is kernel-only by default; user
// accesses must be explicitly granted by an enabled foreground segment.
constexpr BackgroundMap makeDefaultBackgroundMap() noexcept {
    BackgroundMap map{};
    constexpr std::uint32_t region_size = 0x1000'0000u;

    for (std::size_t i = 0; i < map.size(); ++i) {
        const auto index = static_cast<std::uint32_t>(i);
        map[i].start_address = index * region_size;
        map[i].end_address =
            i + 1u == map.size() ? 0xffff'ffffu : (index + 1u) * region_size - 1u;
        map[i].access_rights =
            makeAccessRights(RingAccess::ReadWriteExecute, RingAccess::None);
        map[i].memory_type = 0x002u;
    }
    return map;
}

inline constexpr BackgroundMap kDefaultBackgroundMap = makeDefaultBackgroundMap();

enum class UpdateError : std::uint8_t {
    None = 0,
    IndexOutOfRange,
    MisalignedAddress,
    ReservedAccessRights,
    ReservedMemoryType,
    LockedEntry,
    LockedNextStart,
    NonMonotonicAddress,
    InvalidBackgroundMap,
};

struct UpdateResult {
    UpdateError error = UpdateError::None;
    std::size_t segment_index = kNoSegment;

    constexpr bool ok() const noexcept { return error == UpdateError::None; }
    constexpr explicit operator bool() const noexcept { return ok(); }
};

enum class AccessFault : std::uint8_t {
    None = 0,
    InvalidSize,
    AddressOverflow,
    InvalidBackgroundMap,
    ReadDenied,
    WriteDenied,
    ExecuteDenied,
};

inline constexpr std::size_t kMaxAccessSpans = 64;

struct AccessSpan {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;
    bool foreground = false;
    std::uint8_t segment = static_cast<std::uint8_t>(kNoSegment);
    std::uint8_t access_rights = 0;
    std::uint16_t memory_type = 0;
    bool allowed = false;
};

struct AccessReport {
    bool allowed = false;
    AccessFault fault = AccessFault::None;
    AccessKind access = AccessKind::Read;
    PrivilegeRing ring = PrivilegeRing::Kernel;
    std::uint32_t address = 0;
    std::uint32_t size = 0;
    std::uint64_t end_exclusive = 0;
    bool crossed_boundary = false;
    std::uint32_t denied_address = 0;
    std::uint8_t denied_segment = static_cast<std::uint8_t>(kNoSegment);
    std::size_t denied_span = 0;
    std::size_t span_count = 0;
    std::array<AccessSpan, kMaxAccessSpans> spans{};

    constexpr bool ok() const noexcept { return allowed; }
    constexpr explicit operator bool() const noexcept { return allowed; }
};

const char* updateErrorText(UpdateError error) noexcept;
const char* accessFaultText(AccessFault fault) noexcept;

class MpuEngine {
public:
    MpuEngine() noexcept;
    explicit MpuEngine(const BackgroundMap& background) noexcept;

    bool isBackgroundMapValid() const noexcept;
    const BackgroundMap& backgroundMap() const noexcept;

    SegmentSnapshot segment(std::size_t index) const noexcept;
    bool hasSegment(std::size_t index) const noexcept;

    // The update is transactional: the visible table is changed only when all
    // ordering, field-width, alignment and lock checks pass.
    UpdateResult writeSegment(std::size_t index,
                              const SegmentDescriptor& descriptor) noexcept;

    // Locking is monotonic. There is deliberately no unlock operation.
    UpdateResult lockSegment(std::size_t index) noexcept;

    std::uint32_t enabledMask() const noexcept;
    void setEnabledMask(std::uint32_t mask) noexcept;

    AccessReport check(std::uint32_t address, std::uint32_t size,
                       AccessKind access, PrivilegeRing ring) const noexcept;
    AccessReport checkRead(std::uint32_t address, std::uint32_t size,
                           PrivilegeRing ring) const noexcept;
    AccessReport checkWrite(std::uint32_t address, std::uint32_t size,
                            PrivilegeRing ring) const noexcept;
    AccessReport checkFetch(std::uint32_t address, std::uint32_t size,
                            PrivilegeRing ring) const noexcept;

private:
    struct Segment {
        std::uint32_t start_address = 0;
        bool valid = false;
        bool locked = false;
        std::uint8_t access_rights = 0;
        std::uint16_t memory_type = 0;
    };

    static bool validBackgroundMap(const BackgroundMap& background) noexcept;
    static bool validOrder(const std::array<Segment, kForegroundSegmentCount>& table) noexcept;
    std::size_t ownerOf(std::uint64_t address) const noexcept;
    std::size_t backgroundRegionOf(std::uint32_t address) const noexcept;

    BackgroundMap background_{};
    bool background_map_valid_ = false;
    std::uint32_t enabled_mask_ = 0;
    std::array<Segment, kForegroundSegmentCount> segments_{};
};

}  // namespace xtensa_mpu

#endif  // XTENSA_MPU_XTENSA_MPU_HPP
