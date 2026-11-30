#pragma once

#include "common.hpp"

#include <cstdint>
#include <string>

namespace pku_audit {

// Thin wrapper over the 32-bit PKRU bitmap.
// For every protection key p:
//   bit 2*p     = AD (access disable, blocks reads and writes when set)
//   bit 2*p + 1 = WD (write disable, blocks writes only when set)
class PkruRegister {
public:
    static constexpr std::uint32_t kDenyMask = 0xFFFFFFFFU;
    static constexpr std::uint32_t kAllowMask = 0x00000000U;

    constexpr PkruRegister() noexcept = default;

    constexpr explicit PkruRegister(std::uint32_t raw) noexcept
        : value_(raw) {}

    static constexpr PkruRegister denyAll() noexcept {
        return PkruRegister{kDenyMask};
    }

    static constexpr PkruRegister allowAll() noexcept {
        return PkruRegister{kAllowMask};
    }

    constexpr std::uint32_t raw() const noexcept { return value_; }

    constexpr bool accessDisabled(unsigned pkey) const noexcept {
        return (value_ & accessDisableBit(pkey)) != 0U;
    }

    constexpr bool writeDisabled(unsigned pkey) const noexcept {
        return (value_ & writeDisableBit(pkey)) != 0U;
    }

    constexpr bool readable(unsigned pkey) const noexcept {
        return !accessDisabled(pkey);
    }

    constexpr bool writable(unsigned pkey) const noexcept {
        return !accessDisabled(pkey) && !writeDisabled(pkey);
    }

    constexpr void setAccessDisable(unsigned pkey) noexcept {
        value_ |= accessDisableBit(pkey);
    }

    constexpr void clearAccessDisable(unsigned pkey) noexcept {
        value_ &= ~accessDisableBit(pkey);
    }

    constexpr void setWriteDisable(unsigned pkey) noexcept {
        value_ |= writeDisableBit(pkey);
    }

    constexpr void clearWriteDisable(unsigned pkey) noexcept {
        value_ &= ~writeDisableBit(pkey);
    }

    constexpr void denyKey(unsigned pkey) noexcept {
        setAccessDisable(pkey);
        setWriteDisable(pkey);
    }

    constexpr void allowKey(unsigned pkey) noexcept {
        clearAccessDisable(pkey);
        clearWriteDisable(pkey);
    }

    // Returns true when AD=1 and WD=1 for every key in the list.
    bool fullyDeniesAll(const int* pkeys, std::size_t count) const noexcept {
        for (std::size_t i = 0; i < count; ++i) {
            const unsigned pkey = static_cast<unsigned>(pkeys[i]);
            if (!accessDisabled(pkey) || !writeDisabled(pkey)) {
                return false;
            }
        }
        return true;
    }

    std::string toString() const;

    constexpr bool operator==(const PkruRegister& other) const noexcept {
        return value_ == other.value_;
    }

    constexpr bool operator!=(const PkruRegister& other) const noexcept {
        return value_ != other.value_;
    }

private:
    std::uint32_t value_ = kAllowMask;
};

}  // namespace pku_audit
