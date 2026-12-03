// SPDX-License-Identifier: MIT
//
// Security audit trail for DOE mailbox decisions. Every accept/deny/reject and
// every lease contention event is recorded with enough context to attribute
// it to a party and session. The built-in AuditLog is thread-safe; integrators
// can also supply a callback sink (e.g. forward to a syslog/TEE audit channel).

#pragma once

#include "doe/types.hpp"
#include "doe/whitelist.hpp"

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace doe {

enum class AuditCategory {
    ObjectAccepted,        // Frame passed boundary + policy checks
    FrameRejected,          // Malformed length/fragment/frame
    PolicyDenied,          // Vendor/Protocol whitelist rejection
    SessionOpened,
    SessionClosed,
    LeaseGranted,
    LeaseContention,       // Concurrent party rejected/queued on busy mailbox
    FragmentRejected,      // Sequence/bounds failure in reassembly
    TransferAborted,
    DeviceError,
    IoError
};

const char* toString(AuditCategory category);

struct AuditEvent {
    std::uint64_t sequence = 0;
    std::uint64_t timestamp_ms = 0; // Injectable clock; 0 when unavailable
    AuditCategory category = AuditCategory::FrameRejected;
    ErrorCode code = ErrorCode::Ok;
    std::string party;
    std::uint64_t session_id = 0;
    ProtocolId protocol;
    std::uint32_t length_dwords = 0;
    std::string detail;

    std::string oneLine() const;
};

class AuditSink {
public:
    virtual ~AuditSink() = default;
    virtual void record(const AuditEvent& event) = 0;
};

// Thread-safe in-memory audit log (also usable as an AuditSink).
class AuditLog : public AuditSink {
public:
    void record(const AuditEvent& event) override;

    // Assigns a monotonic sequence number and stores the event.
    AuditEvent append(AuditCategory category, ErrorCode code,
                      const std::string& party, std::uint64_t session_id,
                      ProtocolId protocol = ProtocolId{},
                      std::uint32_t length_dwords = 0,
                      std::string detail = {},
                      std::uint64_t timestamp_ms = 0);

    std::vector<AuditEvent> events() const;
    std::vector<AuditEvent> take();
    std::size_t size() const;
    void clear();

    // Number of events matching a category (thread-safe).
    std::size_t count(AuditCategory category) const;

private:
    mutable std::mutex mutex_;
    std::vector<AuditEvent> events_;
    std::uint64_t next_sequence_ = 1;
};

// Forwards every event to a user-supplied callable.
class CallbackAuditSink : public AuditSink {
public:
    explicit CallbackAuditSink(std::function<void(const AuditEvent&)> callback)
        : callback_(std::move(callback)) {}

    void record(const AuditEvent& event) override {
        if (callback_) {
            callback_(event);
        }
    }

private:
    std::function<void(const AuditEvent&)> callback_;
};

} // namespace doe
