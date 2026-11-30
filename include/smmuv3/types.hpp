#ifndef SMMUV3_TYPES_HPP
#define SMMUV3_TYPES_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace smmuv3 {

constexpr std::size_t kSteBytes = 64;
constexpr std::size_t kCdBytes = 64;
constexpr std::size_t kL1StdBytes = 8;
constexpr std::size_t kDescriptorBytes = 8;
constexpr std::size_t kCommandBytes = 16;
constexpr std::size_t kEventBytes = 32;

enum class Granule : std::uint8_t {
    G4K = 0,
    G16K = 1,
    G64K = 2,
};

enum class StreamTableMode : std::uint8_t {
    Linear = 0,
    TwoLevel = 1,
};

enum class SteConfig : std::uint8_t {
    Abort = 0b000,
    Bypass = 0b100,
    Stage1Only = 0b101,
    Stage2Only = 0b110,
    Nested = 0b111,
};

enum class AccessType : std::uint8_t {
    Read = 0,
    Write = 1,
    Execute = 2,
};

enum class FaultClass : std::uint8_t {
    TT = 0,
    IN = 1,
    CD = 2,
    ST = 3,
};

enum class EventType : std::uint8_t {
    None = 0x00,
    C_BAD_STREAMID = 0x02,
    F_STE_FETCH = 0x03,
    C_BAD_STE = 0x04,
    F_CD_FETCH = 0x09,
    C_BAD_CD = 0x0A,
    F_TRANSLATION = 0x10,
    F_ADDR_SIZE = 0x11,
    F_ACCESS = 0x12,
    F_PERMISSION = 0x13,
    C_BAD_CMDQ = 0x30,
};

enum class EventReason : std::uint8_t {
    None = 0,
    BadSpan = 1,
    BadConfig = 2,
    BadStreamId = 3,
    BadPointer = 4,
    Abort = 5,
    InvalidDescriptor = 6,
    AddressSize = 7,
    AccessDenied = 8,
    IllegalCommand = 9,
    ReservedBits = 10,
    QueueFull = 11,
};

struct Permissions {
    bool read{false};
    bool write{false};
    bool execute_privileged{false};
    bool execute_unprivileged{false};
    bool privileged{false};
    bool unprivileged{false};

    [[nodiscard]] static Permissions all() noexcept {
        return Permissions{true, true, true, true, true, true};
    }

    [[nodiscard]] static Permissions none() noexcept {
        return Permissions{};
    }

    [[nodiscard]] bool allows(AccessType access, bool is_privileged) const noexcept {
        const bool privilege_ok = is_privileged ? privileged : unprivileged;
        switch (access) {
        case AccessType::Read:
            return read && privilege_ok;
        case AccessType::Write:
            return write && privilege_ok;
        case AccessType::Execute:
            return is_privileged ? execute_privileged : execute_unprivileged;
        }
        return false;
    }
};

[[nodiscard]] inline Permissions intersect(const Permissions& lhs,
                                           const Permissions& rhs) noexcept {
    return Permissions{
        lhs.read && rhs.read,
        lhs.write && rhs.write,
        lhs.execute_privileged && rhs.execute_privileged,
        lhs.execute_unprivileged && rhs.execute_unprivileged,
        lhs.privileged && rhs.privileged,
        lhs.unprivileged && rhs.unprivileged,
    };
}

struct Event {
    EventType type{EventType::None};
    EventReason reason{EventReason::None};
    FaultClass cls{FaultClass::ST};
    bool s2{false};
    bool ipa_valid{false};
    std::uint16_t stream_id{0};
    std::uint16_t ssid{0};
    bool ssid_valid{false};
    std::uint64_t addr{0};
    std::uint64_t va{0};
    std::uint16_t vmid{0};
};

struct TranslationResult {
    bool ok{false};
    bool tlb_hit{false};
    std::uint64_t pa{0};
    std::uint64_t ipa{0};
    Permissions permissions{};
    Event event{};
};

[[nodiscard]] inline const char* to_string(EventType type) noexcept {
    switch (type) {
    case EventType::None:
        return "NONE";
    case EventType::C_BAD_STE:
        return "C_BAD_STE";
    case EventType::C_BAD_STREAMID:
        return "C_BAD_STREAMID";
    case EventType::F_STE_FETCH:
        return "F_STE_FETCH";
    case EventType::C_BAD_CD:
        return "C_BAD_CD";
    case EventType::F_CD_FETCH:
        return "F_CD_FETCH";
    case EventType::F_TRANSLATION:
        return "F_TRANSLATION";
    case EventType::F_ADDR_SIZE:
        return "F_ADDR_SIZE";
    case EventType::F_ACCESS:
        return "F_ACCESS";
    case EventType::F_PERMISSION:
        return "F_PERMISSION";
    case EventType::C_BAD_CMDQ:
        return "C_BAD_CMDQ";
    }
    return "UNKNOWN";
}

[[nodiscard]] inline const char* to_string(FaultClass cls) noexcept {
    switch (cls) {
    case FaultClass::TT:
        return "TT";
    case FaultClass::IN:
        return "IN";
    case FaultClass::CD:
        return "CD";
    case FaultClass::ST:
        return "ST";
    }
    return "UNKNOWN";
}

[[nodiscard]] inline const char* to_string(SteConfig config) noexcept {
    switch (config) {
    case SteConfig::Abort:
        return "ABORT";
    case SteConfig::Bypass:
        return "BYPASS";
    case SteConfig::Stage1Only:
        return "S1";
    case SteConfig::Stage2Only:
        return "S2";
    case SteConfig::Nested:
        return "S1+S2";
    }
    return "UNKNOWN";
}

namespace detail {

[[nodiscard]] inline std::uint64_t load_le64(const std::uint8_t* data) noexcept {
    std::uint64_t value = 0;
    for (unsigned int i = 0; i < 8U; ++i) {
        value |= static_cast<std::uint64_t>(data[i]) << (8U * i);
    }
    return value;
}

inline void store_le64(std::uint8_t* data, std::uint64_t value) noexcept {
    for (unsigned int i = 0; i < 8U; ++i) {
        data[i] = static_cast<std::uint8_t>((value >> (8U * i)) & 0xFFU);
    }
}

[[nodiscard]] inline std::uint64_t bit_mask(unsigned int width) noexcept {
    if (width >= 64U) {
        return ~static_cast<std::uint64_t>(0);
    }
    return (static_cast<std::uint64_t>(1) << width) - 1U;
}

} // namespace detail

} // namespace smmuv3

#endif // SMMUV3_TYPES_HPP
