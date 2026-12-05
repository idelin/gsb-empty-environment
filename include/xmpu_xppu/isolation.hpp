#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace xmpu_xppu {

inline constexpr std::uint64_t kAddress40Mask =
    (std::uint64_t{1} << 40U) - std::uint64_t{1};
inline constexpr std::uint64_t kGranule4Kb = std::uint64_t{1} << 12U;
inline constexpr std::uint64_t kGranule1Mb = std::uint64_t{1} << 20U;
inline constexpr std::size_t kXmpuRegionCount = 16;
inline constexpr std::size_t kXppuApertureCount = 384;
inline constexpr std::size_t kXppuMasterCount = 20;
inline constexpr std::uint16_t kSmidMask10 = 0x03FFU;

enum class FaultKind : std::uint8_t {
    none,
    invalidArgument,
    addressRange,
    addressDecode,
    smidMismatch,
    securityViolation,
    readDenied,
    writeDenied,
    strictOverlap,
    configConflict,
    alignment,
    locked,
    apertureParity,
    masterParity,
};

constexpr std::string_view toString(FaultKind kind) noexcept
{
    switch (kind) {
    case FaultKind::none:
        return "none";
    case FaultKind::invalidArgument:
        return "invalid-argument";
    case FaultKind::addressRange:
        return "address-range";
    case FaultKind::addressDecode:
        return "address-decode";
    case FaultKind::smidMismatch:
        return "smid-mismatch";
    case FaultKind::securityViolation:
        return "security-violation";
    case FaultKind::readDenied:
        return "read-denied";
    case FaultKind::writeDenied:
        return "write-denied";
    case FaultKind::strictOverlap:
        return "strict-overlap";
    case FaultKind::configConflict:
        return "config-conflict";
    case FaultKind::alignment:
        return "alignment";
    case FaultKind::locked:
        return "locked";
    case FaultKind::apertureParity:
        return "aperture-parity";
    case FaultKind::masterParity:
        return "master-parity";
    }
    return "unknown";
}

struct AxiTransaction {
    std::uint64_t address{0};
    std::uint32_t bytes{1};
    std::uint16_t smid{0};
    bool write{false};
    bool secure{true};
};

struct ArbitrationResult {
    bool allowed{false};
    bool error{false};
    bool poisoned{false};
    FaultKind reason{FaultKind::none};
    std::uint32_t checkedSegments{0};
    std::uint64_t faultAddress{0};
};

struct WriteResult {
    bool accepted{false};
    FaultKind reason{FaultKind::none};
};

struct ValidationResult {
    bool valid{true};
    FaultKind reason{FaultKind::none};
    std::size_t first{0};
    std::size_t second{0};
};

inline constexpr std::uint32_t kXmpuCtrlDefWrAllowed = std::uint32_t{1} << 0U;
inline constexpr std::uint32_t kXmpuCtrlDefRdAllowed = std::uint32_t{1} << 1U;
inline constexpr std::uint32_t kXmpuCtrlAlignCfg = std::uint32_t{1} << 2U;
inline constexpr std::uint32_t kXmpuCtrlPoisonEn = std::uint32_t{1} << 3U;
inline constexpr std::uint32_t kXmpuCtrlHideIverr = std::uint32_t{1} << 4U;

inline constexpr std::uint32_t kXmpuRegionEnable = std::uint32_t{1} << 0U;
inline constexpr std::uint32_t kXmpuRegionRdAllowed = std::uint32_t{1} << 1U;
inline constexpr std::uint32_t kXmpuRegionWrAllowed = std::uint32_t{1} << 2U;
inline constexpr std::uint32_t kXmpuRegionNs = std::uint32_t{1} << 3U;
inline constexpr std::uint32_t kXmpuRegionNsCheckType = std::uint32_t{1} << 4U;
inline constexpr std::uint32_t kXmpuRegionStrictChecking = std::uint32_t{1} << 5U;

inline constexpr std::uint32_t kXmpuIsrAddress = std::uint32_t{1} << 0U;
inline constexpr std::uint32_t kXmpuIsrSmid = std::uint32_t{1} << 1U;
inline constexpr std::uint32_t kXmpuIsrSecurity = std::uint32_t{1} << 2U;
inline constexpr std::uint32_t kXmpuIsrPermission = std::uint32_t{1} << 3U;
inline constexpr std::uint32_t kXmpuIsrStrictConflict = std::uint32_t{1} << 4U;
inline constexpr std::uint32_t kXmpuIsrAlignment = std::uint32_t{1} << 5U;
inline constexpr std::uint32_t kXmpuIsrLock = std::uint32_t{1} << 6U;

struct XmpuControl {
    bool defWrAllowed{false};
    bool defRdAllowed{false};
    bool align1Mb{false};
    bool poisonEn{false};
    bool hideIverr{false};
};

constexpr std::uint32_t encodeXmpuControl(const XmpuControl& ctrl) noexcept
{
    return (ctrl.defWrAllowed ? kXmpuCtrlDefWrAllowed : 0U) |
           (ctrl.defRdAllowed ? kXmpuCtrlDefRdAllowed : 0U) |
           (ctrl.align1Mb ? kXmpuCtrlAlignCfg : 0U) |
           (ctrl.poisonEn ? kXmpuCtrlPoisonEn : 0U) |
           (ctrl.hideIverr ? kXmpuCtrlHideIverr : 0U);
}

constexpr XmpuControl decodeXmpuControl(std::uint32_t word) noexcept
{
    return XmpuControl{
        (word & kXmpuCtrlDefWrAllowed) != 0U,
        (word & kXmpuCtrlDefRdAllowed) != 0U,
        (word & kXmpuCtrlAlignCfg) != 0U,
        (word & kXmpuCtrlPoisonEn) != 0U,
        (word & kXmpuCtrlHideIverr) != 0U,
    };
}

struct XmpuLock {
    bool regWrDis{false};
};

struct XmpuRegion {
    std::uint64_t start{0};
    std::uint64_t end{0};
    std::uint16_t smid{0};
    std::uint16_t smidMask{0};
    bool enable{false};
    bool rdAllowed{false};
    bool wrAllowed{false};
    bool regionNs{false};
    bool nsCheckType{false};
    bool strictChecking{false};
};

constexpr std::uint32_t encodeXmpuRegionConfig(const XmpuRegion& region) noexcept
{
    return (region.enable ? kXmpuRegionEnable : 0U) |
           (region.rdAllowed ? kXmpuRegionRdAllowed : 0U) |
           (region.wrAllowed ? kXmpuRegionWrAllowed : 0U) |
           (region.regionNs ? kXmpuRegionNs : 0U) |
           (region.nsCheckType ? kXmpuRegionNsCheckType : 0U) |
           (region.strictChecking ? kXmpuRegionStrictChecking : 0U);
}

constexpr std::uint32_t encodeXmpuMaster(std::uint16_t smid,
                                          std::uint16_t smidMask) noexcept
{
    return (static_cast<std::uint32_t>(smid) & kSmidMask10) |
           ((static_cast<std::uint32_t>(smidMask) & kSmidMask10) << 10U);
}

struct XmpuStatus {
    std::uint32_t isr{0};
    std::uint32_t errStatus1{0};
    std::uint32_t errStatus2{0};
    std::uint64_t faultAddress{0};
    std::uint16_t faultSmid{0};
    std::uint16_t faultRegion{0xFFFFU};
    bool faultLatched{false};
};

class Xmpu {
public:
    Xmpu() = default;

    XmpuControl control() const noexcept;
    WriteResult writeControl(const XmpuControl& ctrl) noexcept;
    WriteResult writeControlWord(std::uint32_t word) noexcept;

    WriteResult setRegWrDis() noexcept;
    bool regWrDis() const noexcept;
    XmpuLock lock() const noexcept;

    std::optional<XmpuRegion> region(std::size_t index) const noexcept;
    WriteResult writeRegion(std::size_t index, const XmpuRegion& region) noexcept;
    WriteResult writeRegionStart(std::size_t index, std::uint64_t start) noexcept;
    WriteResult writeRegionEnd(std::size_t index, std::uint64_t end) noexcept;
    WriteResult writeRegionMaster(std::size_t index, std::uint16_t smid,
                                  std::uint16_t smidMask) noexcept;
    WriteResult writeRegionConfig(std::size_t index,
                                  std::uint32_t configWord) noexcept;

    ArbitrationResult arbitrate(const AxiTransaction& transaction) noexcept;
    ValidationResult validateConfig() const noexcept;

    XmpuStatus status() const noexcept;
    void clearIsr() noexcept;

    static constexpr std::uint64_t granuleFor(const XmpuControl& ctrl) noexcept
    {
        return ctrl.align1Mb ? kGranule1Mb : kGranule4Kb;
    }

private:
    static bool validIndex(std::size_t index) noexcept;
    static bool validRegionForGranule(const XmpuRegion& region,
                                      std::uint64_t granule) noexcept;
    bool regionSmidMatches(const XmpuRegion& region,
                           std::uint16_t smid) const noexcept;
    ArbitrationResult checkSegment(const AxiTransaction& transaction,
                                   std::uint64_t segmentStart,
                                   std::uint64_t segmentEnd,
                                   std::uint32_t checkedSegments) noexcept;
    void latchTransactionFault(FaultKind reason,
                               const AxiTransaction& transaction,
                               std::uint64_t faultAddress,
                               std::uint16_t regionIndex) noexcept;
    void latchRegisterFault(FaultKind reason, std::uint16_t regionIndex) noexcept;

    XmpuControl ctrl_{};
    std::array<XmpuRegion, kXmpuRegionCount> regions_{};
    XmpuLock lock_{};
    std::uint32_t isr_{0};
    std::uint64_t faultAddress_{0};
    std::uint16_t faultSmid_{0};
    std::uint16_t faultRegion_{0xFFFFU};
    bool faultLatched_{false};
};

enum class ApertureSize : std::uint8_t {
    kb32,
    kb64,
    mb1,
    mb512,
};

constexpr std::uint64_t apertureSizeBytes(ApertureSize size) noexcept
{
    switch (size) {
    case ApertureSize::kb32:
        return std::uint64_t{32} * 1024U;
    case ApertureSize::kb64:
        return std::uint64_t{64} * 1024U;
    case ApertureSize::mb1:
        return std::uint64_t{1} * 1024U * 1024U;
    case ApertureSize::mb512:
        return std::uint64_t{512} * 1024U * 1024U;
    }
    return 0;
}

inline constexpr std::uint32_t kXppuCtrlEnable = std::uint32_t{1} << 0U;
inline constexpr std::uint32_t kXppuCtrlMidParityEn = std::uint32_t{1} << 1U;
inline constexpr std::uint32_t kXppuCtrlAperParityEn = std::uint32_t{1} << 2U;

inline constexpr std::uint32_t kXppuIsrAperParity = std::uint32_t{1} << 0U;
inline constexpr std::uint32_t kXppuIsrMidParity = std::uint32_t{1} << 1U;
inline constexpr std::uint32_t kXppuIsrAccess = std::uint32_t{1} << 2U;
inline constexpr std::uint32_t kXppuIsrSecurity = std::uint32_t{1} << 3U;
inline constexpr std::uint32_t kXppuIsrConfig = std::uint32_t{1} << 4U;
inline constexpr std::uint32_t kXppuIsrLock = std::uint32_t{1} << 5U;

constexpr bool evenParity(std::uint32_t value) noexcept
{
    value ^= value >> 16U;
    value ^= value >> 8U;
    value ^= value >> 4U;
    value ^= value >> 2U;
    value ^= value >> 1U;
    return (value & 1U) != 0U;
}

constexpr std::uint8_t computeMasterParity(std::uint16_t mid,
                                           std::uint16_t midm) noexcept
{
    const std::uint32_t word =
        (static_cast<std::uint32_t>(mid) & kSmidMask10) |
        ((static_cast<std::uint32_t>(midm) & kSmidMask10) << 10U);
    std::uint8_t parity = 0;
    for (std::uint32_t group = 0; group < 5U; ++group) {
        if (evenParity((word >> (group * 4U)) & 0x0FU)) {
            parity |= static_cast<std::uint8_t>(1U << group);
        }
    }
    return parity;
}

constexpr std::uint8_t computeApertureParity(std::uint32_t permissions,
                                             bool tz) noexcept
{
    const std::uint32_t word = permissions & 0x000FFFFFU;
    std::uint8_t parity = 0;
    for (std::uint32_t group = 0; group < 4U; ++group) {
        if (evenParity((word >> (group * 4U)) & 0x0FU)) {
            parity |= static_cast<std::uint8_t>(1U << group);
        }
    }
    const std::uint32_t finalGroup =
        ((word >> 16U) & 0x0FU) | (tz ? 0x10U : 0U);
    if (evenParity(finalGroup)) {
        parity |= static_cast<std::uint8_t>(0x10U);
    }
    return parity;
}

struct XppuControl {
    bool enable{true};
    bool midParityEn{false};
    bool aperParityEn{false};
};

constexpr std::uint32_t encodeXppuControl(const XppuControl& ctrl) noexcept
{
    return (ctrl.enable ? kXppuCtrlEnable : 0U) |
           (ctrl.midParityEn ? kXppuCtrlMidParityEn : 0U) |
           (ctrl.aperParityEn ? kXppuCtrlAperParityEn : 0U);
}

constexpr XppuControl decodeXppuControl(std::uint32_t word) noexcept
{
    return XppuControl{
        (word & kXppuCtrlEnable) != 0U,
        (word & kXppuCtrlMidParityEn) != 0U,
        (word & kXppuCtrlAperParityEn) != 0U,
    };
}

struct XppuMasterId {
    std::uint16_t mid{0};
    std::uint16_t midm{0};
    std::uint8_t parity{0};
};

struct XppuAperture {
    std::uint64_t base{0};
    ApertureSize size{ApertureSize::kb32};
    std::uint32_t midPermissions{0};
    bool tz{false};
    std::uint8_t parity{0};
    bool enabled{false};
};

inline constexpr std::uint32_t kXppuAperturePermissionMask = 0x000FFFFFU;
inline constexpr std::uint8_t kXppuParityMask = 0x1FU;

struct XppuStatus {
    std::uint32_t isr{0};
    std::uint32_t errStatus1{0};
    std::uint32_t errStatus2{0};
    std::uint64_t faultAddress{0};
    std::uint16_t faultIndex{0x1FFU};
    bool faultLatched{false};
};

class Xppu {
public:
    Xppu() = default;

    XppuControl control() const noexcept;
    WriteResult writeControl(const XppuControl& ctrl) noexcept;
    WriteResult writeControlWord(std::uint32_t word) noexcept;

    WriteResult setRegWrDis() noexcept;
    bool regWrDis() const noexcept;

    std::optional<XppuAperture> aperture(std::size_t index) const noexcept;
    std::optional<XppuMasterId> masterId(std::size_t index) const noexcept;

    WriteResult programAperture(std::size_t index, std::uint64_t base,
                                ApertureSize size,
                                std::uint32_t midPermissions,
                                bool tz) noexcept;
    WriteResult writeAperture(std::size_t index,
                              const XppuAperture& aperture) noexcept;
    WriteResult clearAperture(std::size_t index) noexcept;

    WriteResult configureMasterId(std::size_t index, std::uint16_t mid,
                                  std::uint16_t midm) noexcept;
    WriteResult writeMasterId(std::size_t index,
                              const XppuMasterId& master) noexcept;

    ArbitrationResult arbitrate(const AxiTransaction& transaction) noexcept;
    ValidationResult validateConfig() const noexcept;

    XppuStatus status() const noexcept;
    void clearIsr() noexcept;

private:
    static bool validIndex(std::size_t index, std::size_t limit) noexcept;
    static bool validAperture(const XppuAperture& aperture) noexcept;
    static bool rangesOverlap(std::uint64_t firstStart,
                              std::uint64_t firstEnd,
                              std::uint64_t secondStart,
                              std::uint64_t secondEnd) noexcept;
    static std::uint32_t popcount10(std::uint16_t value) noexcept;

    std::size_t matchingMasterIndex(std::uint16_t smid) const noexcept;
    ArbitrationResult checkSegment(const AxiTransaction& transaction,
                                   std::uint64_t segmentStart,
                                   std::uint64_t segmentEnd,
                                   std::uint32_t checkedSegments) noexcept;
    void latchTransactionFault(FaultKind reason,
                               const AxiTransaction& transaction,
                               std::uint64_t faultAddress,
                               std::uint16_t index) noexcept;
    void latchRegisterFault(FaultKind reason, std::uint16_t index) noexcept;

    XppuControl ctrl_{};
    std::array<XppuAperture, kXppuApertureCount> apertures_{};
    std::array<XppuMasterId, kXppuMasterCount> masters_{};
    bool regWrDis_{false};
    std::uint32_t isr_{0};
    std::uint64_t faultAddress_{0};
    std::uint16_t faultIndex_{0x1FFU};
    bool faultLatched_{false};
};

} // namespace xmpu_xppu
