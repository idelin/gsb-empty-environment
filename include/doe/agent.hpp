// SPDX-License-Identifier: MIT
//
// Device security management agent integration point.
//
// DoeSecurityAgent is the facade the device-management stack calls to perform
// DOE authentication / security-negotiation exchanges. For every call it:
//   1. enforces the Vendor/Protocol whitelist and length policy on the request;
//   2. opens a party-scoped isolated session and takes the exclusive mailbox
//      lease (concurrent parties are serialized, never merged);
//   3. drives the DOE mailbox register state machine (write DWs -> GO -> poll
//      STATUS -> read response DWs);
//   4. strictly reassembles and validates the response frame and applies the
//      same whitelist before handing the object to the caller;
//   5. aborts on any transport/framing/device failure and records audit events.

#pragma once

#include "doe/audit.hpp"
#include "doe/discovery.hpp"
#include "doe/mailbox.hpp"
#include "doe/session.hpp"
#include "doe/whitelist.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace doe {

struct AgentPollConfig {
    // Maximum STATUS polls while waiting for DATA_READY / ERROR.
    std::uint32_t max_status_polls = 100000;
    // Yield the CPU every N polls (0 disables yielding).
    std::uint32_t yield_every = 16;
    // How long a concurrent party waits for the mailbox lease (ms).
    std::uint32_t lease_timeout_ms = 5000;
    // Optional per-poll wait hook (e.g. usleep on real hardware polling).
    std::function<void()> poll_wait;
};

struct AgentConfig {
    SecurityPolicy policy;
    AgentPollConfig poll;
};

class DoeSecurityAgent {
public:
    DoeSecurityAgent(ConfigSpaceIo& io, AgentConfig config = {});

    AuditLog& auditLog() noexcept { return audit_; }
    const AuditLog& auditLog() const noexcept { return audit_; }
    SessionManager& sessions() noexcept { return sessions_; }
    const SessionManager& sessions() const noexcept { return sessions_; }
    DoeMailbox& mailbox() noexcept { return mailbox_; }

    // Attach an additional audit sink (e.g. a syslog/TEE forwarder). The
    // built-in AuditLog always records events.
    void addAuditSink(std::shared_ptr<AuditSink> sink);

    // Synchronous request/response exchange for a named management party.
    // The request object must already be boundary-consistent (payload size
    // matching the header Length and DW aligned).
    Result<DoeDataObject> exchange(const std::string& party,
                                   const DoeDataObject& request);

    // Convenience overload: builds and DW-pads the frame from raw payload.
    Result<DoeDataObject> exchange(const std::string& party,
                                   ProtocolId protocol,
                                   const std::vector<std::uint8_t>& payload);

    // Walk DOE Discovery and return the device's advertised protocol pairs.
    // Each step is itself policy-checked; the returned list is not yet an
    // authorization decision - callers must intersect it with the whitelist
    // (the agent's exchange() already enforces that for subsequent talks).
    Result<std::vector<ProtocolId>> discover(const std::string& party);

private:
    void emit(AuditCategory category, ErrorCode code,
              const std::string& party, std::uint64_t session_id,
              ProtocolId protocol, std::uint32_t length_dwords,
              std::string detail);

    Status runTransaction(DoeSession& session, const DoeDataObject& request,
                           DoeDataObject& response);
    Status waitForReady(std::uint32_t& status_out);

    ConfigSpaceIo& io_;
    AgentConfig config_;
    AuditLog audit_;
    std::vector<std::shared_ptr<AuditSink>> extra_sinks_;
    DoeMailbox mailbox_;
    SessionManager sessions_;
};

} // namespace doe
