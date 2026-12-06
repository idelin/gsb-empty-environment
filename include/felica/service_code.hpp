#pragma once

#include <cstdint>

namespace felica {

enum class ServiceKind {
    Invalid = 0,
    ReadOnly,
    ReadWrite,
    AuthenticatedWrite,
    Decrement
};

struct ServiceCode {
    std::uint16_t value = 0;

    constexpr std::uint16_t attribute() const noexcept {
        return static_cast<std::uint16_t>(value & 0x003Fu);
    }

    constexpr ServiceKind kind() const noexcept {
        switch (attribute()) {
            case 0x08:
            case 0x09:
                return ServiceKind::ReadWrite;
            case 0x0A:
            case 0x0B:
                return ServiceKind::ReadOnly;
            case 0x0C:
            case 0x0D:
            case 0x0E:
            case 0x0F:
                return ServiceKind::AuthenticatedWrite;
            case 0x12:
            case 0x13:
            case 0x14:
            case 0x15:
                return ServiceKind::Decrement;
            default:
                return ServiceKind::Invalid;
        }
    }

    constexpr bool canRead() const noexcept {
        const ServiceKind value_kind = kind();
        return value_kind == ServiceKind::ReadOnly ||
               value_kind == ServiceKind::ReadWrite;
    }

    constexpr bool canWrite() const noexcept {
        const ServiceKind value_kind = kind();
        return value_kind == ServiceKind::ReadWrite ||
               value_kind == ServiceKind::AuthenticatedWrite;
    }

    constexpr bool canDecrement() const noexcept {
        return kind() == ServiceKind::Decrement;
    }
};

constexpr bool operator==(ServiceCode lhs, ServiceCode rhs) noexcept {
    return lhs.value == rhs.value;
}

constexpr bool operator!=(ServiceCode lhs, ServiceCode rhs) noexcept {
    return !(lhs == rhs);
}

constexpr bool operator<(ServiceCode lhs, ServiceCode rhs) noexcept {
    return lhs.value < rhs.value;
}

}  // namespace felica
