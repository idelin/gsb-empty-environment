// SPDX-License-Identifier: MIT

#include "doe/audit.hpp"

#include <cstdio>
#include <sstream>

namespace doe {

const char* toString(AuditCategory category) {
    switch (category) {
        case AuditCategory::ObjectAccepted: return "OBJECT_ACCEPTED";
        case AuditCategory::FrameRejected: return "FRAME_REJECTED";
        case AuditCategory::PolicyDenied: return "POLICY_DENIED";
        case AuditCategory::SessionOpened: return "SESSION_OPENED";
        case AuditCategory::SessionClosed: return "SESSION_CLOSED";
        case AuditCategory::LeaseGranted: return "LEASE_GRANTED";
        case AuditCategory::LeaseContention: return "LEASE_CONTENTION";
        case AuditCategory::FragmentRejected: return "FRAGMENT_REJECTED";
        case AuditCategory::TransferAborted: return "TRANSFER_ABORTED";
        case AuditCategory::DeviceError: return "DEVICE_ERROR";
        case AuditCategory::IoError: return "IO_ERROR";
    }
    return "UNKNOWN";
}

std::string AuditEvent::oneLine() const {
    std::ostringstream oss;
    oss << '#' << sequence << ' ' << toString(category);
    if (!party.empty()) {
        oss << " party=" << party;
    }
    if (session_id != 0) {
        oss << " session=" << session_id;
    }
    if (protocol.vendor_id != 0 || protocol.type != 0) {
        oss << " proto=" << protocol.str();
    }
    if (length_dwords != 0) {
        oss << " len_dw=" << length_dwords;
    }
    if (code != ErrorCode::Ok) {
        oss << " code=" << toString(code);
    }
    if (!detail.empty()) {
        oss << " :: " << detail;
    }
    return oss.str();
}

void AuditLog::record(const AuditEvent& event) {
    std::lock_guard<std::mutex> lock(mutex_);
    events_.push_back(event);
}

AuditEvent AuditLog::append(AuditCategory category, ErrorCode code,
                            const std::string& party,
                            std::uint64_t session_id, ProtocolId protocol,
                            std::uint32_t length_dwords, std::string detail,
                            std::uint64_t timestamp_ms) {
    AuditEvent event;
    event.category = category;
    event.code = code;
    event.party = party;
    event.session_id = session_id;
    event.protocol = protocol;
    event.length_dwords = length_dwords;
    event.detail = std::move(detail);
    event.timestamp_ms = timestamp_ms;

    std::lock_guard<std::mutex> lock(mutex_);
    event.sequence = next_sequence_++;
    events_.push_back(event);
    return event;
}

std::vector<AuditEvent> AuditLog::events() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return events_;
}

std::vector<AuditEvent> AuditLog::take() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<AuditEvent> result;
    result.swap(events_);
    return result;
}

std::size_t AuditLog::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return events_.size();
}

void AuditLog::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    events_.clear();
}

std::size_t AuditLog::count(AuditCategory category) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t result = 0;
    for (const AuditEvent& event : events_) {
        if (event.category == category) {
            ++result;
        }
    }
    return result;
}

} // namespace doe
