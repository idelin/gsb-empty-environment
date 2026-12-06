#include "s2/security_level.hpp"

namespace s2 {

S2Status securityLevelFromKeyMask(std::uint8_t key_mask, SecurityLevel* level) {
    if (level == nullptr) {
        return S2Status::InvalidArgument;
    }
    switch (key_mask) {
        case securityKeyMask(SecurityLevel::Unauthenticated):
            *level = SecurityLevel::Unauthenticated;
            return S2Status::Ok;
        case securityKeyMask(SecurityLevel::Authenticated):
            *level = SecurityLevel::Authenticated;
            return S2Status::Ok;
        case securityKeyMask(SecurityLevel::AccessControl):
            *level = SecurityLevel::AccessControl;
            return S2Status::Ok;
        default:
            return S2Status::InvalidArgument;
    }
}

const char* securityLevelName(SecurityLevel level) {
    switch (level) {
        case SecurityLevel::Unauthenticated:
            return "Unauthenticated";
        case SecurityLevel::Authenticated:
            return "Authenticated";
        case SecurityLevel::AccessControl:
            return "AccessControl";
    }
    return "Unknown";
}

bool SequenceWindow8::accept(std::uint8_t sequence) {
    if (!snapshot_.initialized) {
        snapshot_.initialized = true;
        snapshot_.newest = sequence;
        snapshot_.bitmap = 1U;
        return true;
    }

    const std::uint8_t forward = static_cast<std::uint8_t>(sequence - snapshot_.newest);
    if (forward == 0) {
        return false;
    }

    if (forward < window_size_) {
        std::uint32_t shifted = snapshot_.bitmap << forward;
        if (window_size_ < 32) {
            const std::uint32_t mask = (1U << window_size_) - 1U;
            shifted &= mask;
        }
        snapshot_.bitmap = shifted | 1U;
        snapshot_.newest = sequence;
        return true;
    }

    const std::uint8_t backward = static_cast<std::uint8_t>(snapshot_.newest - sequence);
    if (backward >= 1 && backward < window_size_) {
        const std::uint32_t bit = 1U << backward;
        if ((snapshot_.bitmap & bit) != 0) {
            return false;
        }
        snapshot_.bitmap |= bit;
        return true;
    }

    if (forward <= 127) {
        snapshot_.newest = sequence;
        snapshot_.bitmap = 1U;
        return true;
    }

    return false;
}

bool SequenceWindow8::contains(std::uint8_t sequence) const {
    if (!snapshot_.initialized) {
        return false;
    }
    if (sequence == snapshot_.newest) {
        return true;
    }
    const std::uint8_t backward = static_cast<std::uint8_t>(snapshot_.newest - sequence);
    if (backward >= 1 && backward < window_size_) {
        return (snapshot_.bitmap & (1U << backward)) != 0;
    }
    return false;
}

void SequenceWindow8::reset(std::uint8_t next_sequence) {
    snapshot_ = Snapshot{};
    snapshot_.newest = next_sequence;
}

}  // namespace s2
