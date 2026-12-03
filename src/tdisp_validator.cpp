#include "tdisp/tdisp_validator.hpp"

#include <algorithm>
#include <cstdint>
#include <string>

namespace tdisp {

namespace {

bool isPowerOfTwo(uint64_t value) noexcept {
    return value != 0 && (value & (value - 1u)) == 0;
}

bool isAligned(uint64_t value, uint64_t alignment) noexcept {
    return isPowerOfTwo(alignment) && (value & (alignment - 1u)) == 0;
}

}  // namespace

TdispValidator::TdispValidator(
    std::vector<AddressWindow> allowedWindows) noexcept
    : allowedWindows_(std::move(allowedWindows)) {}

bool TdispValidator::isTransitionAllowed(TdiState from, TdiState to) noexcept {
    if (from == to) {
        return false;
    }
    switch (from) {
        case TdiState::Insecure:
            return to == TdiState::Locked || to == TdiState::Error;
        case TdiState::Locked:
            return to == TdiState::Running || to == TdiState::Insecure ||
                   to == TdiState::Error;
        case TdiState::Running:
            return to == TdiState::Locked || to == TdiState::Error;
        case TdiState::Error:
            return to == TdiState::Insecure;
    }
    return false;
}

bool TdispValidator::rangesOverlap(const MmioRange& first,
                                   const MmioRange& second) noexcept {
    return first.gpa < second.gpa + second.size &&
           second.gpa < first.gpa + first.size;
}

bool TdispValidator::sameRanges(Span<const MmioRange> first,
                                Span<const MmioRange> second) noexcept {
    if (first.size() != second.size()) {
        return false;
    }
    for (std::size_t i = 0; i < first.size(); ++i) {
        if (first[i] != second[i]) {
            return false;
        }
    }
    return true;
}

bool TdispValidator::overlapsOccupied(
    const MmioRange& range,
    Span<const MmioRange> occupied) const noexcept {
    for (const auto& other : occupied) {
        if (rangesOverlap(range, other)) {
            return true;
        }
    }
    return false;
}

ValidationResult TdispValidator::validateRangeShape(
    const MmioRange& range) const noexcept {
    if (range.size == 0) {
        return ValidationResult::failure(
            TdispStatus::MmioRangeEmpty,
            "MMIO range at GPA 0x" + std::to_string(range.gpa) +
                " has zero size");
    }
    if (range.gpa > UINT64_MAX - (range.size - 1u)) {
        return ValidationResult::failure(
            TdispStatus::MmioRangeOverflow,
            "MMIO range starting at GPA 0x" + std::to_string(range.gpa) +
                " overflows the 64-bit address space");
    }
    if (!isPowerOfTwo(range.size)) {
        return ValidationResult::failure(
            TdispStatus::MmioRangeNotPowerOfTwo,
            "MMIO range size " + std::to_string(range.size) +
                " is not a power of two");
    }
    if (!isAligned(range.gpa, range.size)) {
        return ValidationResult::failure(
            TdispStatus::MmioRangeNotAligned,
            "MMIO range GPA 0x" + std::to_string(range.gpa) +
                " is not naturally aligned to its size");
    }

    const uint64_t endExclusive = range.gpa + range.size;
    bool insideWindow = false;
    for (const auto& window : allowedWindows_) {
        if (window.size == 0) {
            continue;
        }
        const uint64_t windowEnd = window.base + window.size;
        if (range.gpa >= window.base && endExclusive <= windowEnd) {
            insideWindow = true;
            break;
        }
    }
    if (!insideWindow) {
        return ValidationResult::failure(
            TdispStatus::MmioOutOfBounds,
            "MMIO range [0x" + std::to_string(range.gpa) + ", 0x" +
                std::to_string(endExclusive) +
                ") is not contained in any platform-allowed address window");
    }
    return ValidationResult::success();
}

ValidationResult TdispValidator::validateMmioRanges(
    Span<const MmioRange> ranges) const noexcept {
    for (std::size_t i = 0; i < ranges.size(); ++i) {
        ValidationResult shape = validateRangeShape(ranges[i]);
        if (!shape) {
            shape.detail = "range[" + std::to_string(i) + "]: " +
                           shape.detail;
            return shape;
        }
        for (std::size_t j = 0; j < i; ++j) {
            if (rangesOverlap(ranges[j], ranges[i])) {
                return ValidationResult::failure(
                    TdispStatus::MmioSelfOverlap,
                    "MMIO range[" + std::to_string(i) +
                        "] overlaps range[" + std::to_string(j) +
                        "] within the same interface report");
            }
        }
    }
    return ValidationResult::success();
}

ValidationResult TdispValidator::validateReport(
    const TdiContext& context,
    const InterfaceReport& report) const noexcept {
    if (context.state == TdiState::Error) {
        return ValidationResult::failure(
            TdispStatus::RejectedInErrorState,
            "interface report rejected while TDI is in Error state");
    }
    if (report.reportSequence <= context.lastReportSequence) {
        return ValidationResult::failure(
            TdispStatus::StaleReportSequence,
            "report sequence " + std::to_string(report.reportSequence) +
                " is not newer than last observed sequence " +
                std::to_string(context.lastReportSequence));
    }
    if (isZero(report.configDigest)) {
        return ValidationResult::failure(
            TdispStatus::ConfigDigestMissing,
            "interface report carries no configuration space digest");
    }

    ValidationResult mmio =
        validateMmioRanges(Span<const MmioRange>(report.mmioRanges));
    if (!mmio) {
        return mmio;
    }

    if (context.state == TdiState::Locked ||
        context.state == TdiState::Running) {
        if (report.configDigest != context.configBaseline) {
            return ValidationResult::failure(
                TdispStatus::ConfigDigestMismatch,
                "configuration space changed after lock: report digest does "
                "not match the lock-time baseline");
        }
        if (!sameRanges(Span<const MmioRange>(report.mmioRanges),
                        Span<const MmioRange>(context.mmioBaseline))) {
            return ValidationResult::failure(
                TdispStatus::MmioBaselineMismatch,
                "MMIO mapping changed after lock: report does not match the "
                "lock-time baseline mapping");
        }
    }
    return ValidationResult::success();
}

ValidationResult TdispValidator::validateLock(
    const TdiContext& context,
    const LockRequest& request) const noexcept {
    if (context.state == TdiState::Error) {
        return ValidationResult::failure(
            TdispStatus::RejectedInErrorState,
            "lock request rejected while TDI is in Error state");
    }
    if (context.state != TdiState::Insecure) {
        return ValidationResult::failure(
            TdispStatus::InvalidStateTransition,
            "LOCK_INTERFACE is only legal in Insecure state, current state is " +
                std::string(toString(context.state)));
    }
    if (!request.requester.valid()) {
        return ValidationResult::failure(
            TdispStatus::InvalidTenant,
            "lock request does not name a valid confidential tenant");
    }
    if (isZero(request.expectedConfigDigest)) {
        return ValidationResult::failure(
            TdispStatus::ConfigDigestMissing,
            "lock request must pin a non-empty configuration space baseline");
    }
    ValidationResult mmio =
        validateMmioRanges(Span<const MmioRange>(request.baselineMmio));
    if (!mmio) {
        return mmio;
    }
    return ValidationResult::success();
}

ValidationResult TdispValidator::validateStateChange(
    const TdiContext& context,
    const StateChangeRequest& request) const noexcept {
    if (!request.requester.valid()) {
        return ValidationResult::failure(
            TdispStatus::InvalidTenant,
            "state change request does not name a valid requester");
    }
    if (context.state == TdiState::Error &&
        request.targetState != TdiState::Insecure) {
        return ValidationResult::failure(
            TdispStatus::RejectedInErrorState,
            "only recovery to Insecure is accepted while TDI is in Error "
            "state");
    }
    if (!isTransitionAllowed(context.state, request.targetState)) {
        return ValidationResult::failure(
            TdispStatus::InvalidStateTransition,
            std::string("illegal transition ") + toString(context.state) +
                " -> " + toString(request.targetState));
    }

    // Once a TDI is bound, only its owning tenant may move it.
    if (context.owner.valid() &&
        context.state != TdiState::Insecure &&
        request.requester != context.owner) {
        return ValidationResult::failure(
            TdispStatus::WrongTenant,
            "TDI is owned by another confidential tenant");
    }

    if (request.verifyConfigDigest &&
        (context.state == TdiState::Locked ||
         context.state == TdiState::Running)) {
        if (isZero(request.observedConfigDigest)) {
            return ValidationResult::failure(
                TdispStatus::ConfigDigestMissing,
                "post-lock state change requires an observed config digest");
        }
        if (request.observedConfigDigest != context.configBaseline) {
            return ValidationResult::failure(
                TdispStatus::ConfigDigestMismatch,
                "configuration space mutation detected: observed digest does "
                "not match the lock-time baseline");
        }
    }
    return ValidationResult::success();
}

}  // namespace tdisp
