#pragma once

#include <mutex>
#include <unordered_map>
#include <vector>

#include "tdisp_types.hpp"
#include "tdisp_validator.hpp"

namespace tdisp {

// Embeddable security-monitor facade. Owns per-TDI security contexts,
// serializes concurrent access, enforces tenant ownership and guarantees that
// no device interface is handed to a confidential guest unless every report
// it produced was policy-compliant.
class TdispMonitor {
public:
    explicit TdispMonitor(std::vector<AddressWindow> allowedWindows) noexcept;

    // Platform bring-up: register/deregister the TDIs discovered on a device.
    ValidationResult registerInterface(const TdiId& id);
    ValidationResult deregisterInterface(const TdiId& id);

    // Interception point for every DEVICE_INTERFACE_REPORT before the monitor
    // may use any of its contents. Rejected reports never advance state.
    ValidationResult interceptReport(const InterfaceReport& report);

    // LOCK_INTERFACE_REQUEST: binds the TDI to the requester and freezes the
    // configuration/MMIO baselines.
    ValidationResult lockInterface(const LockRequest& request);

    // REQUEST_INTERFACE_STATE lifecycle transitions.
    ValidationResult requestStateChange(const StateChangeRequest& request);

    // Final gate invoked immediately before passthrough binding.
    ValidationResult authorizePassthrough(const TdiId& id,
                                          TenantId requester) const;

    // Snapshot read of a TDI context; returns false if unknown.
    bool getContext(const TdiId& id, TdiContext& out) const;
    TdiState getState(const TdiId& id) const;

    // Recovery hook: move an interface into Error, then back to Insecure.
    ValidationResult forceError(const TdiId& id, const std::string& reason);
    ValidationResult recover(const TdiId& id);

    std::size_t interfaceCount() const;
    const TdispValidator& validator() const noexcept { return validator_; }

private:
    TdiContext* findLocked(const TdiId& id) noexcept;
    const TdiContext* findLocked(const TdiId& id) const noexcept;
    ValidationResult rejectForError(TdiContext& context, TdispStatus status,
                                    const std::string& detail);
    ValidationResult checkCrossTenant(TdiContext& context,
                                      Span<const MmioRange> ranges);

    TdispValidator validator_;
    std::unordered_map<uint64_t, TdiContext> contexts_;
    mutable std::mutex mutex_;
};

}  // namespace tdisp
