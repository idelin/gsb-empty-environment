#include "tdisp/tdisp_monitor.hpp"

#include <string>
#include <utility>

namespace tdisp {

TdispMonitor::TdispMonitor(
    std::vector<AddressWindow> allowedWindows) noexcept
    : validator_(std::move(allowedWindows)) {}

TdiContext* TdispMonitor::findLocked(const TdiId& id) noexcept {
    auto it = contexts_.find(id.pack());
    return it == contexts_.end() ? nullptr : &it->second;
}

const TdiContext* TdispMonitor::findLocked(const TdiId& id) const noexcept {
    auto it = contexts_.find(id.pack());
    return it == contexts_.end() ? nullptr : &it->second;
}

ValidationResult TdispMonitor::rejectForError(
    TdiContext& context, TdispStatus status, const std::string& detail) {
    context.state = TdiState::Error;
    ++context.errorCount;
    return ValidationResult::failure(status, detail);
}

ValidationResult TdispMonitor::checkCrossTenant(
    TdiContext& context, Span<const MmioRange> ranges) {
    for (const auto& candidate : ranges) {
        for (auto& entry : contexts_) {
            TdiContext& other = entry.second;
            if (other.id == context.id || other.state == TdiState::Insecure ||
                other.state == TdiState::Error || !other.owner.valid()) {
                continue;
            }
            if (validator_.overlapsOccupied(
                    candidate, Span<const MmioRange>(other.mmioBaseline))) {
                return rejectForError(
                    context, TdispStatus::CrossTenantMmioConflict,
                    "MMIO GPA 0x" + std::to_string(candidate.gpa) +
                        " claimed by " + toString(context.id) +
                        " overlaps a mapping already owned by tenant " +
                        std::to_string(other.owner.value) + " on " +
                        toString(other.id));
            }
        }
    }
    return ValidationResult::success();
}

ValidationResult TdispMonitor::registerInterface(const TdiId& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (findLocked(id) != nullptr) {
        return ValidationResult::failure(
            TdispStatus::InterfaceAlreadyRegistered,
            "TDI " + toString(id) + " is already registered");
    }
    TdiContext context;
    context.id = id;
    contexts_.emplace(id.pack(), std::move(context));
    return ValidationResult::success();
}

ValidationResult TdispMonitor::deregisterInterface(const TdiId& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    TdiContext* context = findLocked(id);
    if (context == nullptr) {
        return ValidationResult::failure(
            TdispStatus::UnknownInterface,
            "cannot deregister unknown TDI " + toString(id));
    }
    if (context->owner.valid()) {
        return ValidationResult::failure(
            TdispStatus::InterfaceStillBound,
            "TDI " + toString(id) +
                " is still bound to a tenant; unlock it before deregistration");
    }
    contexts_.erase(id.pack());
    return ValidationResult::success();
}

ValidationResult TdispMonitor::interceptReport(
    const InterfaceReport& report) {
    std::lock_guard<std::mutex> lock(mutex_);
    TdiContext* context = findLocked(report.tdi);
    if (context == nullptr) {
        return ValidationResult::failure(
            TdispStatus::UnknownInterface,
            "report from unregistered TDI " + toString(report.tdi));
    }

    ValidationResult result = validator_.validateReport(*context, report);
    if (!result) {
        // A malformed or policy-violating report is treated as a device
        // security failure: quarantine the interface and block passthrough.
        return rejectForError(*context, result.status, result.detail);
    }

    result = checkCrossTenant(
        *context, Span<const MmioRange>(report.mmioRanges));
    if (!result) {
        return result;
    }

    context->lastReportSequence = report.reportSequence;
    if (context->state == TdiState::Insecure) {
        // Pre-lock reports simply describe the interface; they do not bind
        // anything, but their latest mapping view is retained for auditing.
        context->mmioBaseline = report.mmioRanges;
        context->configBaseline = report.configDigest;
    }
    return ValidationResult::success();
}

ValidationResult TdispMonitor::lockInterface(const LockRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    TdiContext* context = findLocked(request.tdi);
    if (context == nullptr) {
        return ValidationResult::failure(
            TdispStatus::UnknownInterface,
            "lock request for unknown TDI " + toString(request.tdi));
    }

    ValidationResult result = validator_.validateLock(*context, request);
    if (!result) {
        if (context->state == TdiState::Error) {
            return result;
        }
        return rejectForError(*context, result.status, result.detail);
    }

    result = checkCrossTenant(
        *context, Span<const MmioRange>(request.baselineMmio));
    if (!result) {
        return result;
    }

    context->state = TdiState::Locked;
    context->owner = request.requester;
    context->configBaseline = request.expectedConfigDigest;
    context->mmioBaseline = request.baselineMmio;
    return ValidationResult::success();
}

ValidationResult TdispMonitor::requestStateChange(
    const StateChangeRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    TdiContext* context = findLocked(request.tdi);
    if (context == nullptr) {
        return ValidationResult::failure(
            TdispStatus::UnknownInterface,
            "state change for unknown TDI " + toString(request.tdi));
    }

    ValidationResult result =
        validator_.validateStateChange(*context, request);
    if (!result) {
        // Ownership and frozen-config violations are attacks; other
        // validation failures in a healthy interface are quarantined too.
        if (context->state == TdiState::Error &&
            result.status == TdispStatus::RejectedInErrorState) {
            return result;
        }
        return rejectForError(*context, result.status, result.detail);
    }

    context->state = request.targetState;
    if (request.targetState == TdiState::Insecure) {
        // Full unlock releases the tenant binding and all frozen baselines.
        context->owner = TenantId::none();
        context->configBaseline = ConfigDigest{};
        context->mmioBaseline.clear();
    }
    return ValidationResult::success();
}

ValidationResult TdispMonitor::authorizePassthrough(
    const TdiId& id, TenantId requester) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const TdiContext* context = findLocked(id);
    if (context == nullptr) {
        return ValidationResult::failure(
            TdispStatus::UnknownInterface,
            "passthrough denied for unknown TDI " + toString(id));
    }
    if (context->state != TdiState::Running) {
        return ValidationResult::failure(
            TdispStatus::InvalidStateTransition,
            "passthrough denied: TDI " + toString(id) + " is in state " +
                toString(context->state) + ", expected Running");
    }
    if (!requester.valid() || requester != context->owner) {
        return ValidationResult::failure(
            TdispStatus::WrongTenant,
            "passthrough denied: requester does not own TDI " + toString(id));
    }
    if (isZero(context->configBaseline) || context->mmioBaseline.empty()) {
        return ValidationResult::failure(
            TdispStatus::ConfigDigestMissing,
            "passthrough denied: TDI " + toString(id) +
                " has no frozen configuration/MMIO baseline");
    }
    return ValidationResult::success();
}

bool TdispMonitor::getContext(const TdiId& id, TdiContext& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const TdiContext* context = findLocked(id);
    if (context == nullptr) {
        return false;
    }
    out = *context;
    return true;
}

TdiState TdispMonitor::getState(const TdiId& id) const {
    TdiContext context;
    return getContext(id, context) ? context.state : TdiState::Error;
}

ValidationResult TdispMonitor::forceError(const TdiId& id,
                                          const std::string& reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    TdiContext* context = findLocked(id);
    if (context == nullptr) {
        return ValidationResult::failure(
            TdispStatus::UnknownInterface,
            "cannot quarantine unknown TDI " + toString(id));
    }
    context->state = TdiState::Error;
    ++context->errorCount;
    context->owner = TenantId::none();
    context->mmioBaseline.clear();
    context->configBaseline = ConfigDigest{};
    return ValidationResult::failure(TdispStatus::RejectedInErrorState,
                                     "TDI " + toString(id) +
                                         " quarantined by monitor: " + reason);
}

ValidationResult TdispMonitor::recover(const TdiId& id) {
    std::lock_guard<std::mutex> lock(mutex_);
    TdiContext* context = findLocked(id);
    if (context == nullptr) {
        return ValidationResult::failure(
            TdispStatus::UnknownInterface,
            "cannot recover unknown TDI " + toString(id));
    }
    if (context->state != TdiState::Error) {
        return ValidationResult::failure(
            TdispStatus::InvalidStateTransition,
            "recovery only allowed from Error state, current state is " +
                std::string(toString(context->state)));
    }
    context->state = TdiState::Insecure;
    context->owner = TenantId::none();
    context->configBaseline = ConfigDigest{};
    context->mmioBaseline.clear();
    context->lastReportSequence = 0;
    return ValidationResult::success();
}

std::size_t TdispMonitor::interfaceCount() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return contexts_.size();
}

}  // namespace tdisp
