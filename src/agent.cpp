// SPDX-License-Identifier: MIT

#include "doe/agent.hpp"

#include <chrono>
#include <thread>
#include <utility>

namespace doe {

namespace {

AuditCategory categoryFor(ErrorCode code) {
    switch (code) {
        case ErrorCode::IoError:
            return AuditCategory::IoError;
        case ErrorCode::MailboxError:
        case ErrorCode::DataNotReady:
        case ErrorCode::MailboxBusy:
            return AuditCategory::DeviceError;
        case ErrorCode::Aborted:
            return AuditCategory::TransferAborted;
        case ErrorCode::BadFragmentSequence:
        case ErrorCode::FragmentSizeInvalid:
            return AuditCategory::FragmentRejected;
        case ErrorCode::VendorNotAllowed:
        case ErrorCode::ProtocolNotAllowed:
        case ErrorCode::WhitelistEmpty:
        case ErrorCode::PolicyViolation:
            return AuditCategory::PolicyDenied;
        default:
            return AuditCategory::FrameRejected;
    }
}

std::uint64_t steadyClockMs() {
    using namespace std::chrono;
    return static_cast<std::uint64_t>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch())
            .count());
}

} // namespace

DoeSecurityAgent::DoeSecurityAgent(ConfigSpaceIo& io, AgentConfig config)
    : io_(io),
      config_(std::move(config)),
      mailbox_(io_),
      sessions_(config_.policy, &audit_, steadyClockMs) {}

void DoeSecurityAgent::addAuditSink(std::shared_ptr<AuditSink> sink) {
    if (sink != nullptr) {
        extra_sinks_.push_back(std::move(sink));
    }
}

void DoeSecurityAgent::emit(AuditCategory category, ErrorCode code,
                            const std::string& party,
                            std::uint64_t session_id, ProtocolId protocol,
                            std::uint32_t length_dwords, std::string detail) {
    AuditEvent event = audit_.append(category, code, party, session_id,
                                      protocol, length_dwords, std::move(detail),
                                      steadyClockMs());
    for (const auto& sink : extra_sinks_) {
        sink->record(event);
    }
}

Status DoeSecurityAgent::waitForReady(std::uint32_t& status_out) {
    for (std::uint32_t poll = 0; poll < config_.poll.max_status_polls; ++poll) {
        std::uint32_t status = 0;
        Status read_status = mailbox_.readStatus(status);
        if (!read_status.ok()) {
            return read_status;
        }
        status_out = status;
        if ((status & spec::kStatusError) != 0) {
            return Status::failure(ErrorCode::MailboxError,
                                   "device asserted DOE Status Error");
        }
        if ((status & spec::kStatusDataReady) != 0) {
            return Status::success();
        }
        if (config_.poll.poll_wait) {
            config_.poll.poll_wait();
        } else if (config_.poll.yield_every != 0 &&
                   poll % config_.poll.yield_every == 0) {
            std::this_thread::yield();
        }
    }
    return Status::failure(
        ErrorCode::DataNotReady,
        "timed out waiting for DOE Data Object Ready after " +
            std::to_string(config_.poll.max_status_polls) + " status polls");
}

Status DoeSecurityAgent::runTransaction(DoeSession& session,
                                       const DoeDataObject& request,
                                       DoeDataObject& response) {
    std::uint32_t status_reg = 0;
    Status status = mailbox_.readStatus(status_reg);
    if (!status.ok()) {
        session.markFailed(status.code, status.message);
        return status;
    }

    if ((status_reg & spec::kStatusBusy) != 0) {
        for (std::uint32_t poll = 0; poll < config_.poll.max_status_polls;
             ++poll) {
            status = mailbox_.readStatus(status_reg);
            if (!status.ok()) {
                session.markFailed(status.code, status.message);
                return status;
            }
            if ((status_reg & spec::kStatusBusy) == 0) {
                break;
            }
            if (config_.poll.poll_wait) {
                config_.poll.poll_wait();
            } else {
                std::this_thread::yield();
            }
            if (poll + 1 == config_.poll.max_status_polls) {
                status = Status::failure(ErrorCode::MailboxBusy,
                                          "DOE mailbox remains BUSY before request");
                session.markFailed(status.code, status.message);
                return status;
            }
        }
    }

    status = mailbox_.writeObject(request);
    if (!status.ok()) {
        session.markFailed(status.code, status.message);
        return status;
    }

    status = mailbox_.assertGo();
    if (!status.ok()) {
        session.markFailed(status.code, status.message);
        return status;
    }

    std::uint32_t final_status = 0;
    status = waitForReady(final_status);
    if (!status.ok()) {
        session.markFailed(status.code, status.message);
        return status;
    }

    FrameDecoder& decoder = session.decoder();
    decoder.reset();
    status = mailbox_.readObject(decoder,
                                 config_.policy.limits.max_total_dwords);
    if (!status.ok()) {
        session.markFailed(status.code, status.message);
        return status;
    }
    if (!decoder.finished()) {
        status = Status::failure(ErrorCode::NeedMoreData,
                                 "response decoder did not reach object completion");
        session.markFailed(status.code, status.message);
        return status;
    }

    response = decoder.takeObject();
    session.markComplete();
    return Status::success();
}

Result<DoeDataObject> DoeSecurityAgent::exchange(
    const std::string& party, const DoeDataObject& request) {
    if (party.empty()) {
        return Result<DoeDataObject>(ErrorCode::InvalidArgument,
                                     "party identifier must not be empty");
    }

    // Gate 1: outbound boundary + whitelist enforcement.
    Status precheck = config_.policy.inspectObject(request, Direction::Request);
    if (!precheck.ok()) {
        emit(AuditCategory::PolicyDenied, precheck.code, party, 0,
             request.protocol(), request.header.length_dwords,
             precheck.message);
        return Result<DoeDataObject>(precheck);
    }

    Result<std::shared_ptr<DoeSession>> session_result =
        sessions_.openSession(party);
    if (!session_result.ok()) {
        return Result<DoeDataObject>(session_result.status());
    }
    std::shared_ptr<DoeSession> session = session_result.value();

    Result<SessionManager::Lease> lease_result =
        sessions_.lease(session, config_.poll.lease_timeout_ms);
    if (!lease_result.ok()) {
        sessions_.closeSession(session->id());
        return Result<DoeDataObject>(lease_result.status());
    }
    SessionManager::Lease lease = lease_result.take();

    DoeDataObject response;
    Status transaction = runTransaction(*session, request, response);
    if (!transaction.ok()) {
        (void)mailbox_.assertAbort();
        emit(categoryFor(transaction.code), transaction.code, party,
             session->id(), request.protocol(),
             request.header.length_dwords, transaction.message);
        sessions_.closeSession(session->id());
        return Result<DoeDataObject>(transaction);
    }

    // Gate 2: inbound response must satisfy the same length boundary and
    // Vendor/Protocol whitelist. An unauthorized negotiation result is dropped
    // here and never reaches the security management caller.
    Status postcheck =
        config_.policy.inspectObject(response, Direction::Response);
    if (!postcheck.ok()) {
        emit(AuditCategory::PolicyDenied, postcheck.code, party,
             session->id(), response.protocol(),
             response.header.length_dwords, postcheck.message);
        sessions_.closeSession(session->id());
        return Result<DoeDataObject>(postcheck);
    }

    emit(AuditCategory::ObjectAccepted, ErrorCode::Ok, party,
         session->id(), response.protocol(), response.header.length_dwords,
         "DOE exchange completed; request and response passed policy");
    sessions_.closeSession(session->id());
    return response;
}

Result<DoeDataObject> DoeSecurityAgent::exchange(
    const std::string& party, ProtocolId protocol,
    const std::vector<std::uint8_t>& payload) {
    Result<std::vector<std::uint8_t>> framed = encodeFrame(protocol, payload);
    if (!framed.ok()) {
        return Result<DoeDataObject>(framed.status());
    }
    Result<DoeDataObject> object =
        parseFrame(framed.value(), config_.policy.limits);
    if (!object.ok()) {
        return Result<DoeDataObject>(object.status());
    }
    return exchange(party, object.value());
}

Result<std::vector<ProtocolId>> DoeSecurityAgent::discover(
    const std::string& party) {
    std::vector<ProtocolId> advertised;
    std::uint8_t index = 0;

    for (int step = 0; step < 256; ++step) {
        Result<DoeDataObject> request = makeDiscoveryRequest(index);
        if (!request.ok()) {
            return Result<std::vector<ProtocolId>>(request.status());
        }
        Result<DoeDataObject> response = exchange(party, request.value());
        if (!response.ok()) {
            return Result<std::vector<ProtocolId>>(response.status());
        }
        Result<DiscoveryEntry> entry = parseDiscoveryResponse(response.value());
        if (!entry.ok()) {
            return Result<std::vector<ProtocolId>>(entry.status());
        }
        advertised.push_back(entry.value().protocol);
        const std::uint8_t next_index = entry.value().next_index;
        if (next_index == spec::kDiscEndIndex || next_index == index) {
            break;
        }
        index = next_index;
    }
    return advertised;
}

} // namespace doe
