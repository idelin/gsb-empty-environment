#pragma once

#include <vector>

#include "tdisp_types.hpp"

namespace tdisp {

// Stateless policy engine: given a per-TDI context and an incoming TDISP
// message, decides whether the message is admissible. Holds no per-interface
// mutable state so a security monitor can share one instance across cores.
class TdispValidator {
public:
    explicit TdispValidator(std::vector<AddressWindow> allowedWindows) noexcept;

    // Structural and platform-policy checks on an MMIO mapping set:
    // non-empty, no overflow, power-of-two size, natural alignment, inside an
    // allowed address window and no self-overlap.
    ValidationResult validateMmioRanges(
        Span<const MmioRange> ranges) const noexcept;

    // DEVICE_INTERFACE_REPORT: sequence freshness, config digest presence,
    // MMIO shape and, once locked, strict equality with the lock baselines.
    ValidationResult validateReport(const TdiContext& context,
                                    const InterfaceReport& report) const
        noexcept;

    // LOCK_INTERFACE_REQUEST: only from Insecure, with a named tenant and a
    // non-empty configuration baseline.
    ValidationResult validateLock(const TdiContext& context,
                                  const LockRequest& request) const noexcept;

    // REQUEST_INTERFACE_STATE: legal transition, tenant ownership and
    // optional post-lock configuration digest re-verification.
    ValidationResult validateStateChange(
        const TdiContext& context,
        const StateChangeRequest& request) const noexcept;

    // Allowed lifecycle edges of the TDISP interface state machine.
    static bool isTransitionAllowed(TdiState from, TdiState to) noexcept;

    // Half-open interval overlap test, safe for shape-validated ranges.
    static bool rangesOverlap(const MmioRange& first,
                              const MmioRange& second) noexcept;

    // Order-sensitive baseline equality.
    static bool sameRanges(Span<const MmioRange> first,
                           Span<const MmioRange> second) noexcept;

    // True when range overlaps any mapping already occupied by another TDI.
    bool overlapsOccupied(const MmioRange& range,
                          Span<const MmioRange> occupied) const noexcept;

    const std::vector<AddressWindow>& allowedWindows() const noexcept {
        return allowedWindows_;
    }

private:
    ValidationResult validateRangeShape(const MmioRange& range) const noexcept;

    std::vector<AddressWindow> allowedWindows_;
};

}  // namespace tdisp
