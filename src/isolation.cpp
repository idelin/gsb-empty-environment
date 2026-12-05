#include "xmpu_xppu/isolation.hpp"

#include <algorithm>
#include <vector>

namespace xmpu_xppu {
namespace {

constexpr std::uint32_t xmpuIsrFor(FaultKind reason) noexcept
{
    switch (reason) {
    case FaultKind::invalidArgument:
    case FaultKind::addressRange:
    case FaultKind::addressDecode:
        return kXmpuIsrAddress;
    case FaultKind::smidMismatch:
        return kXmpuIsrSmid;
    case FaultKind::securityViolation:
        return kXmpuIsrSecurity;
    case FaultKind::readDenied:
    case FaultKind::writeDenied:
        return kXmpuIsrPermission;
    case FaultKind::strictOverlap:
    case FaultKind::configConflict:
        return kXmpuIsrStrictConflict;
    case FaultKind::alignment:
        return kXmpuIsrAlignment;
    case FaultKind::locked:
        return kXmpuIsrLock;
    case FaultKind::none:
    case FaultKind::apertureParity:
    case FaultKind::masterParity:
        return 0U;
    }
    return 0U;
}

constexpr std::uint32_t xppuIsrFor(FaultKind reason) noexcept
{
    switch (reason) {
    case FaultKind::apertureParity:
        return kXppuIsrAperParity;
    case FaultKind::masterParity:
        return kXppuIsrMidParity;
    case FaultKind::securityViolation:
        return kXppuIsrSecurity;
    case FaultKind::strictOverlap:
    case FaultKind::configConflict:
    case FaultKind::alignment:
        return kXppuIsrConfig;
    case FaultKind::locked:
        return kXppuIsrLock;
    case FaultKind::invalidArgument:
    case FaultKind::addressRange:
    case FaultKind::addressDecode:
    case FaultKind::smidMismatch:
    case FaultKind::readDenied:
    case FaultKind::writeDenied:
        return kXppuIsrAccess;
    case FaultKind::none:
        return 0U;
    }
    return 0U;
}

constexpr bool rangesOverlap(std::uint64_t firstStart,
                             std::uint64_t firstEnd,
                             std::uint64_t secondStart,
                             std::uint64_t secondEnd) noexcept
{
    return firstStart <= secondEnd && secondStart <= firstEnd;
}

} // namespace

XmpuControl Xmpu::control() const noexcept
{
    return ctrl_;
}

WriteResult Xmpu::writeControl(const XmpuControl& ctrl) noexcept
{
    if (lock_.regWrDis) {
        latchRegisterFault(FaultKind::locked, 0xFFFFU);
        return WriteResult{false, FaultKind::locked};
    }

    const std::uint64_t newGranule = granuleFor(ctrl);
    for (std::size_t index = 0; index < regions_.size(); ++index) {
        const XmpuRegion& region = regions_[index];
        if (region.enable && !validRegionForGranule(region, newGranule)) {
            latchRegisterFault(FaultKind::alignment,
                               static_cast<std::uint16_t>(index));
            return WriteResult{false, FaultKind::alignment};
        }
    }
    ctrl_ = ctrl;
    return WriteResult{true, FaultKind::none};
}

WriteResult Xmpu::writeControlWord(std::uint32_t word) noexcept
{
    return writeControl(decodeXmpuControl(word));
}

WriteResult Xmpu::setRegWrDis() noexcept
{
    lock_.regWrDis = true;
    return WriteResult{true, FaultKind::none};
}

bool Xmpu::regWrDis() const noexcept
{
    return lock_.regWrDis;
}

XmpuLock Xmpu::lock() const noexcept
{
    return lock_;
}

std::optional<XmpuRegion> Xmpu::region(std::size_t index) const noexcept
{
    if (!validIndex(index)) {
        return std::nullopt;
    }
    return regions_[index];
}

WriteResult Xmpu::writeRegion(std::size_t index,
                              const XmpuRegion& regionValue) noexcept
{
    if (!validIndex(index)) {
        return WriteResult{false, FaultKind::invalidArgument};
    }
    if (lock_.regWrDis) {
        latchRegisterFault(FaultKind::locked,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::locked};
    }
    if (!validRegionForGranule(regionValue, granuleFor(ctrl_))) {
        latchRegisterFault(FaultKind::alignment,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::alignment};
    }
    regions_[index] = regionValue;
    return WriteResult{true, FaultKind::none};
}

WriteResult Xmpu::writeRegionStart(std::size_t index,
                                   std::uint64_t start) noexcept
{
    if (!validIndex(index)) {
        return WriteResult{false, FaultKind::invalidArgument};
    }
    if (lock_.regWrDis) {
        latchRegisterFault(FaultKind::locked,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::locked};
    }
    XmpuRegion candidate = regions_[index];
    candidate.start = start;
    if (!validRegionForGranule(candidate, granuleFor(ctrl_))) {
        latchRegisterFault(FaultKind::alignment,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::alignment};
    }
    regions_[index] = candidate;
    return WriteResult{true, FaultKind::none};
}

WriteResult Xmpu::writeRegionEnd(std::size_t index, std::uint64_t end) noexcept
{
    if (!validIndex(index)) {
        return WriteResult{false, FaultKind::invalidArgument};
    }
    if (lock_.regWrDis) {
        latchRegisterFault(FaultKind::locked,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::locked};
    }
    XmpuRegion candidate = regions_[index];
    candidate.end = end;
    if (!validRegionForGranule(candidate, granuleFor(ctrl_))) {
        latchRegisterFault(FaultKind::alignment,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::alignment};
    }
    regions_[index] = candidate;
    return WriteResult{true, FaultKind::none};
}

WriteResult Xmpu::writeRegionMaster(std::size_t index, std::uint16_t smid,
                                    std::uint16_t smidMask) noexcept
{
    if (!validIndex(index)) {
        return WriteResult{false, FaultKind::invalidArgument};
    }
    if (lock_.regWrDis) {
        latchRegisterFault(FaultKind::locked,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::locked};
    }
    if (smid > kSmidMask10 || smidMask > kSmidMask10) {
        latchRegisterFault(FaultKind::invalidArgument,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::invalidArgument};
    }
    XmpuRegion candidate = regions_[index];
    candidate.smid = smid;
    candidate.smidMask = smidMask;
    regions_[index] = candidate;
    return WriteResult{true, FaultKind::none};
}

WriteResult Xmpu::writeRegionConfig(std::size_t index,
                                    std::uint32_t configWord) noexcept
{
    if (!validIndex(index)) {
        return WriteResult{false, FaultKind::invalidArgument};
    }
    if (lock_.regWrDis) {
        latchRegisterFault(FaultKind::locked,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::locked};
    }
    XmpuRegion candidate = regions_[index];
    candidate.enable = (configWord & kXmpuRegionEnable) != 0U;
    candidate.rdAllowed = (configWord & kXmpuRegionRdAllowed) != 0U;
    candidate.wrAllowed = (configWord & kXmpuRegionWrAllowed) != 0U;
    candidate.regionNs = (configWord & kXmpuRegionNs) != 0U;
    candidate.nsCheckType = (configWord & kXmpuRegionNsCheckType) != 0U;
    candidate.strictChecking =
        (configWord & kXmpuRegionStrictChecking) != 0U;
    if (!validRegionForGranule(candidate, granuleFor(ctrl_))) {
        latchRegisterFault(FaultKind::alignment,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::alignment};
    }
    regions_[index] = candidate;
    return WriteResult{true, FaultKind::none};
}

ArbitrationResult Xmpu::arbitrate(const AxiTransaction& transaction) noexcept
{
    ArbitrationResult result{};
    result.faultAddress = transaction.address;

    if (transaction.bytes == 0U) {
        result.error = true;
        result.reason = FaultKind::invalidArgument;
        result.poisoned = ctrl_.poisonEn;
        latchTransactionFault(FaultKind::invalidArgument, transaction,
                              transaction.address, 0xFFFFU);
        return result;
    }

    const std::uint64_t byteCount = transaction.bytes - 1U;
    if (transaction.address > kAddress40Mask ||
        byteCount > (kAddress40Mask - transaction.address)) {
        result.error = true;
        result.reason = FaultKind::addressRange;
        result.poisoned = ctrl_.poisonEn;
        latchTransactionFault(FaultKind::addressRange, transaction,
                              transaction.address, 0xFFFFU);
        return result;
    }

    const std::uint64_t firstAddress = transaction.address;
    const std::uint64_t lastAddress = firstAddress + byteCount;
    const std::uint64_t granule = granuleFor(ctrl_);

    for (std::size_t index = 0; index < regions_.size(); ++index) {
        if (regions_[index].enable &&
            !validRegionForGranule(regions_[index], granule)) {
            result.error = true;
            result.reason = FaultKind::alignment;
            result.poisoned = ctrl_.poisonEn;
            latchTransactionFault(FaultKind::alignment, transaction,
                                  transaction.address,
                                  static_cast<std::uint16_t>(index));
            return result;
        }
    }

    std::uint64_t segmentStart = firstAddress;
    std::uint32_t checkedSegments = 0;
    while (segmentStart <= lastAddress) {
        const std::uint64_t segmentEnd =
            std::min(lastAddress, segmentStart | (granule - 1U));
        const ArbitrationResult segmentResult =
            checkSegment(transaction, segmentStart, segmentEnd,
                         checkedSegments + 1U);
        checkedSegments = segmentResult.checkedSegments;
        if (!segmentResult.allowed) {
            return segmentResult;
        }
        if (segmentEnd == lastAddress) {
            break;
        }
        segmentStart = segmentEnd + 1U;
    }

    result.allowed = true;
    result.reason = FaultKind::none;
    result.checkedSegments = checkedSegments;
    return result;
}

ValidationResult Xmpu::validateConfig() const noexcept
{
    const std::uint64_t granule = granuleFor(ctrl_);
    for (std::size_t index = 0; index < regions_.size(); ++index) {
        const XmpuRegion& regionValue = regions_[index];
        if (regionValue.enable &&
            !validRegionForGranule(regionValue, granule)) {
            return ValidationResult{false, FaultKind::alignment, index, index};
        }
    }

    for (std::size_t first = 0; first < regions_.size(); ++first) {
        const XmpuRegion& firstRegion = regions_[first];
        if (!firstRegion.enable || !firstRegion.strictChecking) {
            continue;
        }
        for (std::size_t second = 0; second < regions_.size(); ++second) {
            const XmpuRegion& secondRegion = regions_[second];
            if (first == second || !secondRegion.enable) {
                continue;
            }
            if (rangesOverlap(firstRegion.start, firstRegion.end,
                              secondRegion.start, secondRegion.end)) {
                return ValidationResult{false, FaultKind::strictOverlap,
                                        first, second};
            }
        }
    }
    return ValidationResult{};
}

XmpuStatus Xmpu::status() const noexcept
{
    XmpuStatus snapshot{};
    snapshot.isr = isr_;
    snapshot.faultAddress = faultAddress_;
    snapshot.faultSmid = faultSmid_;
    snapshot.faultRegion = faultRegion_;
    snapshot.faultLatched = faultLatched_;
    snapshot.errStatus1 =
        static_cast<std::uint32_t>(faultAddress_ & 0xFFFFFFFFULL);
    snapshot.errStatus2 =
        static_cast<std::uint32_t>((faultAddress_ >> 32U) & 0xFFULL) |
        (static_cast<std::uint32_t>(faultRegion_) << 8U);
    return snapshot;
}

void Xmpu::clearIsr() noexcept
{
    isr_ = 0U;
    faultAddress_ = 0U;
    faultSmid_ = 0U;
    faultRegion_ = 0xFFFFU;
    faultLatched_ = false;
}

bool Xmpu::validIndex(std::size_t index) noexcept
{
    return index < kXmpuRegionCount;
}

bool Xmpu::validRegionForGranule(const XmpuRegion& regionValue,
                                 std::uint64_t granule) noexcept
{
    if (regionValue.start > regionValue.end ||
        regionValue.start > kAddress40Mask ||
        regionValue.end > kAddress40Mask) {
        return false;
    }
    if (regionValue.smid > kSmidMask10 ||
        regionValue.smidMask > kSmidMask10) {
        return false;
    }
    const std::uint64_t alignMask = granule - 1U;
    return (regionValue.start & alignMask) == 0U &&
           (regionValue.end & alignMask) == alignMask;
}

bool Xmpu::regionSmidMatches(const XmpuRegion& regionValue,
                             std::uint16_t smid) const noexcept
{
    return (smid & regionValue.smidMask) ==
           (regionValue.smid & regionValue.smidMask);
}

ArbitrationResult Xmpu::checkSegment(const AxiTransaction& transaction,
                                     std::uint64_t segmentStart,
                                     std::uint64_t segmentEnd,
                                     std::uint32_t checkedSegments) noexcept
{
    std::size_t strictRegion = kXmpuRegionCount;
    for (std::size_t index = 0; index < regions_.size(); ++index) {
        const XmpuRegion& candidate = regions_[index];
        if (!candidate.enable || !candidate.strictChecking ||
            !rangesOverlap(candidate.start, candidate.end,
                           segmentStart, segmentEnd)) {
            continue;
        }
        for (std::size_t other = 0; other < regions_.size(); ++other) {
            const XmpuRegion& otherRegion = regions_[other];
            if (other == index || !otherRegion.enable) {
                continue;
            }
            if (rangesOverlap(candidate.start, candidate.end,
                              otherRegion.start, otherRegion.end)) {
                strictRegion = index;
                break;
            }
        }
        if (strictRegion != kXmpuRegionCount) {
            break;
        }
    }

    ArbitrationResult result{};
    result.faultAddress = transaction.address;
    result.checkedSegments = checkedSegments;

    if (strictRegion != kXmpuRegionCount) {
        result.error = true;
        result.reason = FaultKind::strictOverlap;
        result.poisoned = ctrl_.poisonEn;
        latchTransactionFault(FaultKind::strictOverlap, transaction,
                              transaction.address,
                              static_cast<std::uint16_t>(strictRegion));
        return result;
    }

    std::size_t selectedRegion = kXmpuRegionCount;
    for (std::size_t index = 0; index < regions_.size(); ++index) {
        const XmpuRegion& candidate = regions_[index];
        if (!candidate.enable || candidate.start > segmentStart ||
            candidate.end < segmentEnd ||
            !regionSmidMatches(candidate, transaction.smid)) {
            continue;
        }
        selectedRegion = index;
    }

    if (selectedRegion == kXmpuRegionCount) {
        const bool defaultAllowed =
            transaction.write ? ctrl_.defWrAllowed : ctrl_.defRdAllowed;
        if (!defaultAllowed) {
            const FaultKind reason =
                transaction.write ? FaultKind::writeDenied
                                  : FaultKind::readDenied;
            result.error = true;
            result.reason = reason;
            result.poisoned = ctrl_.poisonEn;
            latchTransactionFault(reason, transaction, transaction.address,
                                  0xFFFFU);
            return result;
        }
        result.allowed = true;
        result.reason = FaultKind::none;
        return result;
    }

    const XmpuRegion& selected = regions_[selectedRegion];
    if (selected.nsCheckType) {
        const bool domainAllowed =
            transaction.secure ? !selected.regionNs : selected.regionNs;
        if (!domainAllowed) {
            result.error = true;
            result.reason = FaultKind::securityViolation;
            result.poisoned = ctrl_.poisonEn;
            latchTransactionFault(FaultKind::securityViolation, transaction,
                                  transaction.address,
                                  static_cast<std::uint16_t>(selectedRegion));
            return result;
        }
    }

    const bool accessAllowed =
        transaction.write ? selected.wrAllowed : selected.rdAllowed;
    if (!accessAllowed) {
        const FaultKind reason =
            transaction.write ? FaultKind::writeDenied : FaultKind::readDenied;
        result.error = true;
        result.reason = reason;
        result.poisoned = ctrl_.poisonEn;
        latchTransactionFault(reason, transaction, transaction.address,
                              static_cast<std::uint16_t>(selectedRegion));
        return result;
    }

    result.allowed = true;
    result.reason = FaultKind::none;
    return result;
}

void Xmpu::latchTransactionFault(FaultKind reason,
                                 const AxiTransaction& transaction,
                                 std::uint64_t faultAddress,
                                 std::uint16_t regionIndex) noexcept
{
    isr_ |= xmpuIsrFor(reason);
    if (!faultLatched_) {
        faultAddress_ = faultAddress;
        faultSmid_ = transaction.smid;
        faultRegion_ = regionIndex;
        faultLatched_ = true;
    }
}

void Xmpu::latchRegisterFault(FaultKind reason,
                              std::uint16_t regionIndex) noexcept
{
    isr_ |= xmpuIsrFor(reason);
    if (faultRegion_ == 0xFFFFU) {
        faultRegion_ = regionIndex;
    }
}

XppuControl Xppu::control() const noexcept
{
    return ctrl_;
}

WriteResult Xppu::writeControl(const XppuControl& ctrl) noexcept
{
    if (regWrDis_) {
        latchRegisterFault(FaultKind::locked, 0x1FFU);
        return WriteResult{false, FaultKind::locked};
    }
    ctrl_ = ctrl;
    return WriteResult{true, FaultKind::none};
}

WriteResult Xppu::writeControlWord(std::uint32_t word) noexcept
{
    return writeControl(decodeXppuControl(word));
}

WriteResult Xppu::setRegWrDis() noexcept
{
    regWrDis_ = true;
    return WriteResult{true, FaultKind::none};
}

bool Xppu::regWrDis() const noexcept
{
    return regWrDis_;
}

std::optional<XppuAperture> Xppu::aperture(std::size_t index) const noexcept
{
    if (!validIndex(index, kXppuApertureCount)) {
        return std::nullopt;
    }
    return apertures_[index];
}

std::optional<XppuMasterId> Xppu::masterId(std::size_t index) const noexcept
{
    if (!validIndex(index, kXppuMasterCount)) {
        return std::nullopt;
    }
    return masters_[index];
}

WriteResult Xppu::programAperture(std::size_t index, std::uint64_t base,
                                  ApertureSize size,
                                  std::uint32_t midPermissions,
                                  bool tz) noexcept
{
    if (!validIndex(index, kXppuApertureCount)) {
        return WriteResult{false, FaultKind::invalidArgument};
    }
    if (regWrDis_) {
        latchRegisterFault(FaultKind::locked,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::locked};
    }

    XppuAperture candidate{};
    candidate.base = base;
    candidate.size = size;
    candidate.midPermissions = midPermissions;
    candidate.tz = tz;
    candidate.parity = computeApertureParity(midPermissions, tz);
    candidate.enabled = true;
    if (!validAperture(candidate)) {
        latchRegisterFault(FaultKind::alignment,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::alignment};
    }
    apertures_[index] = candidate;
    return WriteResult{true, FaultKind::none};
}

WriteResult Xppu::writeAperture(std::size_t index,
                                const XppuAperture& apertureValue) noexcept
{
    if (!validIndex(index, kXppuApertureCount)) {
        return WriteResult{false, FaultKind::invalidArgument};
    }
    if (regWrDis_) {
        latchRegisterFault(FaultKind::locked,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::locked};
    }
    if (!validAperture(apertureValue)) {
        latchRegisterFault(FaultKind::alignment,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::alignment};
    }
    apertures_[index] = apertureValue;
    return WriteResult{true, FaultKind::none};
}

WriteResult Xppu::clearAperture(std::size_t index) noexcept
{
    if (!validIndex(index, kXppuApertureCount)) {
        return WriteResult{false, FaultKind::invalidArgument};
    }
    if (regWrDis_) {
        latchRegisterFault(FaultKind::locked,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::locked};
    }
    apertures_[index] = XppuAperture{};
    return WriteResult{true, FaultKind::none};
}

WriteResult Xppu::configureMasterId(std::size_t index, std::uint16_t mid,
                                    std::uint16_t midm) noexcept
{
    if (!validIndex(index, kXppuMasterCount)) {
        return WriteResult{false, FaultKind::invalidArgument};
    }
    if (regWrDis_) {
        latchRegisterFault(FaultKind::locked,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::locked};
    }
    if (mid > kSmidMask10 || midm > kSmidMask10) {
        latchRegisterFault(FaultKind::invalidArgument,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::invalidArgument};
    }

    masters_[index] =
        XppuMasterId{mid, midm, computeMasterParity(mid, midm)};
    return WriteResult{true, FaultKind::none};
}

WriteResult Xppu::writeMasterId(std::size_t index,
                                const XppuMasterId& master) noexcept
{
    if (!validIndex(index, kXppuMasterCount)) {
        return WriteResult{false, FaultKind::invalidArgument};
    }
    if (regWrDis_) {
        latchRegisterFault(FaultKind::locked,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::locked};
    }
    if (master.mid > kSmidMask10 || master.midm > kSmidMask10 ||
        (master.parity & static_cast<std::uint8_t>(~kXppuParityMask)) != 0U) {
        latchRegisterFault(FaultKind::invalidArgument,
                           static_cast<std::uint16_t>(index));
        return WriteResult{false, FaultKind::invalidArgument};
    }
    masters_[index] = master;
    return WriteResult{true, FaultKind::none};
}

ArbitrationResult Xppu::arbitrate(const AxiTransaction& transaction) noexcept
{
    ArbitrationResult result{};
    result.faultAddress = transaction.address;

    if (!ctrl_.enable) {
        result.allowed = true;
        result.reason = FaultKind::none;
        return result;
    }

    if (transaction.bytes == 0U) {
        result.error = true;
        result.reason = FaultKind::invalidArgument;
        latchTransactionFault(FaultKind::invalidArgument, transaction,
                              transaction.address, 0x1FFU);
        return result;
    }

    const std::uint64_t byteCount = transaction.bytes - 1U;
    if (transaction.address > kAddress40Mask ||
        byteCount > (kAddress40Mask - transaction.address)) {
        result.error = true;
        result.reason = FaultKind::addressRange;
        latchTransactionFault(FaultKind::addressRange, transaction,
                              transaction.address, 0x1FFU);
        return result;
    }

    for (std::size_t index = 0; index < apertures_.size(); ++index) {
        if (apertures_[index].enabled &&
            !validAperture(apertures_[index])) {
            result.error = true;
            result.reason = FaultKind::configConflict;
            latchTransactionFault(FaultKind::configConflict, transaction,
                                  transaction.address,
                                  static_cast<std::uint16_t>(index));
            return result;
        }
    }

    if (ctrl_.aperParityEn) {
        for (std::size_t index = 0; index < apertures_.size(); ++index) {
            const XppuAperture& entry = apertures_[index];
            if (!entry.enabled) {
                continue;
            }
            if (entry.parity !=
                computeApertureParity(entry.midPermissions, entry.tz)) {
                result.error = true;
                result.reason = FaultKind::apertureParity;
                latchTransactionFault(FaultKind::apertureParity, transaction,
                                      transaction.address,
                                      static_cast<std::uint16_t>(index));
                return result;
            }
        }
    }

    if (ctrl_.midParityEn) {
        for (std::size_t index = 0; index < masters_.size(); ++index) {
            const XppuMasterId& entry = masters_[index];
            if (entry.parity != computeMasterParity(entry.mid, entry.midm)) {
                result.error = true;
                result.reason = FaultKind::masterParity;
                latchTransactionFault(FaultKind::masterParity, transaction,
                                      transaction.address,
                                      static_cast<std::uint16_t>(index));
                return result;
            }
        }
    }

    const std::uint64_t firstAddress = transaction.address;
    const std::uint64_t lastAddress = firstAddress + byteCount;
    std::vector<std::uint64_t> cuts;
    cuts.reserve(apertures_.size() * 2U + 1U);
    cuts.push_back(firstAddress);

    for (const XppuAperture& entry : apertures_) {
        if (!entry.enabled) {
            continue;
        }
        const std::uint64_t start = entry.base;
        const std::uint64_t end =
            entry.base + apertureSizeBytes(entry.size) - 1U;
        if (start > firstAddress && start <= lastAddress) {
            cuts.push_back(start);
        }
        if (end >= firstAddress && end < lastAddress) {
            cuts.push_back(end + 1U);
        }
    }
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());

    std::uint32_t checkedSegments = 0;
    for (std::size_t index = 0; index < cuts.size(); ++index) {
        const std::uint64_t segmentStart = cuts[index];
        const std::uint64_t segmentEnd =
            (index + 1U < cuts.size()) ? cuts[index + 1U] - 1U
                                       : lastAddress;
        const ArbitrationResult segmentResult =
            checkSegment(transaction, segmentStart, segmentEnd,
                         checkedSegments + 1U);
        checkedSegments = segmentResult.checkedSegments;
        if (!segmentResult.allowed) {
            return segmentResult;
        }
    }

    result.allowed = true;
    result.reason = FaultKind::none;
    result.checkedSegments = checkedSegments;
    return result;
}

ValidationResult Xppu::validateConfig() const noexcept
{
    for (std::size_t index = 0; index < apertures_.size(); ++index) {
        const XppuAperture& entry = apertures_[index];
        if (entry.enabled && !validAperture(entry)) {
            return ValidationResult{false, FaultKind::configConflict,
                                    index, index};
        }
    }

    for (std::size_t first = 0; first < apertures_.size(); ++first) {
        const XppuAperture& firstEntry = apertures_[first];
        if (!firstEntry.enabled) {
            continue;
        }
        const std::uint64_t firstStart = firstEntry.base;
        const std::uint64_t firstEnd =
            firstEntry.base + apertureSizeBytes(firstEntry.size) - 1U;
        for (std::size_t second = first + 1U; second < apertures_.size();
             ++second) {
            const XppuAperture& secondEntry = apertures_[second];
            if (!secondEntry.enabled) {
                continue;
            }
            const std::uint64_t secondStart = secondEntry.base;
            const std::uint64_t secondEnd =
                secondEntry.base + apertureSizeBytes(secondEntry.size) - 1U;
            if (rangesOverlap(firstStart, firstEnd, secondStart, secondEnd)) {
                return ValidationResult{false, FaultKind::configConflict,
                                        first, second};
            }
        }
    }

    if (ctrl_.aperParityEn) {
        for (std::size_t index = 0; index < apertures_.size(); ++index) {
            const XppuAperture& entry = apertures_[index];
            if (entry.enabled &&
                entry.parity !=
                    computeApertureParity(entry.midPermissions, entry.tz)) {
                return ValidationResult{false, FaultKind::apertureParity,
                                        index, index};
            }
        }
    }

    if (ctrl_.midParityEn) {
        for (std::size_t index = 0; index < masters_.size(); ++index) {
            const XppuMasterId& entry = masters_[index];
            if (entry.parity != computeMasterParity(entry.mid, entry.midm)) {
                return ValidationResult{false, FaultKind::masterParity,
                                        index, index};
            }
        }
    }
    return ValidationResult{};
}

XppuStatus Xppu::status() const noexcept
{
    XppuStatus snapshot{};
    snapshot.isr = isr_;
    snapshot.faultAddress = faultAddress_;
    snapshot.faultIndex = faultIndex_;
    snapshot.faultLatched = faultLatched_;
    snapshot.errStatus1 =
        static_cast<std::uint32_t>(faultAddress_ & 0xFFFFFFFFULL);
    snapshot.errStatus2 =
        static_cast<std::uint32_t>((faultAddress_ >> 32U) & 0xFFULL) |
        (static_cast<std::uint32_t>(faultIndex_) << 8U);
    return snapshot;
}

void Xppu::clearIsr() noexcept
{
    isr_ = 0U;
    faultAddress_ = 0U;
    faultIndex_ = 0x1FFU;
    faultLatched_ = false;
}

bool Xppu::validIndex(std::size_t index, std::size_t limit) noexcept
{
    return index < limit;
}

bool Xppu::validAperture(const XppuAperture& apertureValue) noexcept
{
    if (!apertureValue.enabled) {
        return true;
    }
    if ((apertureValue.midPermissions & ~kXppuAperturePermissionMask) != 0U ||
        (apertureValue.parity & static_cast<std::uint8_t>(~kXppuParityMask)) !=
            0U) {
        return false;
    }
    const std::uint64_t size = apertureSizeBytes(apertureValue.size);
    if (size == 0U || (apertureValue.base & (size - 1U)) != 0U ||
        apertureValue.base > kAddress40Mask ||
        size - 1U > (kAddress40Mask - apertureValue.base)) {
        return false;
    }
    return true;
}

bool Xppu::rangesOverlap(std::uint64_t firstStart,
                         std::uint64_t firstEnd,
                         std::uint64_t secondStart,
                         std::uint64_t secondEnd) noexcept
{
    return firstStart <= secondEnd && secondStart <= firstEnd;
}

std::uint32_t Xppu::popcount10(std::uint16_t value) noexcept
{
    std::uint32_t count = 0;
    for (std::uint32_t bit = 0; bit < 10U; ++bit) {
        if ((value & (std::uint16_t{1} << bit)) != 0U) {
            ++count;
        }
    }
    return count;
}

std::size_t Xppu::matchingMasterIndex(std::uint16_t smid) const noexcept
{
    std::size_t selected = kXppuMasterCount;
    std::uint32_t selectedSpecificity = 0U;
    for (std::size_t index = 0; index < masters_.size(); ++index) {
        const XppuMasterId& entry = masters_[index];
        if ((smid & entry.midm) != (entry.mid & entry.midm)) {
            continue;
        }
        const std::uint32_t specificity = popcount10(entry.midm);
        if (selected == kXppuMasterCount ||
            specificity > selectedSpecificity ||
            (specificity == selectedSpecificity && index < selected)) {
            selected = index;
            selectedSpecificity = specificity;
        }
    }
    return selected;
}

ArbitrationResult Xppu::checkSegment(const AxiTransaction& transaction,
                                     std::uint64_t segmentStart,
                                     std::uint64_t segmentEnd,
                                     std::uint32_t checkedSegments) noexcept
{
    std::size_t coveringCount = 0;
    std::size_t coveringIndex = kXppuApertureCount;
    for (std::size_t index = 0; index < apertures_.size(); ++index) {
        const XppuAperture& entry = apertures_[index];
        if (!entry.enabled) {
            continue;
        }
        const std::uint64_t end =
            entry.base + apertureSizeBytes(entry.size) - 1U;
        if (entry.base <= segmentStart && end >= segmentEnd) {
            ++coveringCount;
            coveringIndex = index;
        }
    }

    ArbitrationResult result{};
    result.faultAddress = transaction.address;
    result.checkedSegments = checkedSegments;

    if (coveringCount == 0U) {
        result.error = true;
        result.reason = FaultKind::addressDecode;
        latchTransactionFault(FaultKind::addressDecode, transaction,
                              transaction.address, 0x1FFU);
        return result;
    }
    if (coveringCount > 1U) {
        result.error = true;
        result.reason = FaultKind::configConflict;
        latchTransactionFault(FaultKind::configConflict, transaction,
                              transaction.address,
                              static_cast<std::uint16_t>(coveringIndex));
        return result;
    }

    const XppuAperture& entry = apertures_[coveringIndex];
    const std::size_t masterIndex = matchingMasterIndex(transaction.smid);
    if (masterIndex == kXppuMasterCount) {
        result.error = true;
        result.reason = FaultKind::smidMismatch;
        latchTransactionFault(FaultKind::smidMismatch, transaction,
                              transaction.address,
                              static_cast<std::uint16_t>(coveringIndex));
        return result;
    }

    if ((entry.midPermissions & (std::uint32_t{1} << masterIndex)) == 0U) {
        result.error = true;
        const FaultKind reason =
            transaction.write ? FaultKind::writeDenied : FaultKind::readDenied;
        result.reason = reason;
        latchTransactionFault(reason, transaction,
                              transaction.address,
                              static_cast<std::uint16_t>(coveringIndex));
        return result;
    }

    if (!transaction.secure && !entry.tz) {
        result.error = true;
        result.reason = FaultKind::securityViolation;
        latchTransactionFault(FaultKind::securityViolation, transaction,
                              transaction.address,
                              static_cast<std::uint16_t>(coveringIndex));
        return result;
    }

    result.allowed = true;
    result.reason = FaultKind::none;
    return result;
}

void Xppu::latchTransactionFault(FaultKind reason,
                                 const AxiTransaction& transaction,
                                 std::uint64_t faultAddress,
                                 std::uint16_t index) noexcept
{
    static_cast<void>(transaction);
    isr_ |= xppuIsrFor(reason);
    if (!faultLatched_) {
        faultAddress_ = faultAddress;
        faultIndex_ = index;
        faultLatched_ = true;
    }
}

void Xppu::latchRegisterFault(FaultKind reason, std::uint16_t index) noexcept
{
    isr_ |= xppuIsrFor(reason);
    if (faultIndex_ == 0x1FFU) {
        faultIndex_ = index;
    }
}

} // namespace xmpu_xppu
