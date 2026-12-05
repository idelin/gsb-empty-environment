#include "rpki_rtr/rtr.hpp"

#include <chrono>

namespace rpki_rtr {

namespace {

ProtocolError session_error(DiagnosticCode code, WireErrorCode wire_code, std::string message,
                            std::optional<PduType> type = std::nullopt) {
    return ProtocolError{code, wire_code, std::move(message), 0, type};
}

PrefixRecord to_prefix_record(const Pdu& pdu) {
    PrefixRecord record;
    record.address_family = pdu.type == PduType::Ipv4Prefix ? 4 : 6;
    record.address = pdu.address;
    record.prefix_length = pdu.prefix_length;
    record.max_length = pdu.max_length;
    record.asn = pdu.asn;
    return record;
}

RouterKeyRecord to_router_key_record(const Pdu& pdu) {
    RouterKeyRecord record;
    record.asn = pdu.asn;
    record.ski = pdu.ski;
    record.subject_public_key_info = pdu.subject_public_key_info;
    return record;
}

bool apply_record(RouteTable& table, const Pdu& pdu, ProtocolError& error) {
    if (pdu.type == PduType::Ipv4Prefix || pdu.type == PduType::Ipv6Prefix) {
        const PrefixRecord record = to_prefix_record(pdu);
        if (pdu.flags == 1) {
            if (table.prefixes.find(record) != table.prefixes.end()) {
                error = session_error(DiagnosticCode::DuplicateAnnouncement,
                                      WireErrorCode::DuplicateAnnouncement,
                                      "duplicate prefix announcement in staging transaction",
                                      pdu.type);
                return false;
            }
            table.prefixes.insert(record);
        } else {
            const auto iterator = table.prefixes.find(record);
            if (iterator == table.prefixes.end()) {
                error = session_error(DiagnosticCode::WithdrawalUnknownRecord,
                                      WireErrorCode::WithdrawalOfUnknownRecord,
                                      "prefix withdrawal does not match an active record", pdu.type);
                return false;
            }
            table.prefixes.erase(iterator);
        }
        return true;
    }

    if (pdu.type == PduType::RouterKey) {
        const RouterKeyRecord record = to_router_key_record(pdu);
        if (pdu.flags == 1) {
            if (table.router_keys.find(record) != table.router_keys.end()) {
                error = session_error(DiagnosticCode::DuplicateAnnouncement,
                                      WireErrorCode::DuplicateAnnouncement,
                                      "duplicate Router Key announcement in staging transaction",
                                      pdu.type);
                return false;
            }
            table.router_keys.insert(record);
        } else {
            const auto iterator = table.router_keys.find(record);
            if (iterator == table.router_keys.end()) {
                error = session_error(DiagnosticCode::WithdrawalUnknownRecord,
                                      WireErrorCode::WithdrawalOfUnknownRecord,
                                      "Router Key withdrawal does not match an active record",
                                      pdu.type);
                return false;
            }
            table.router_keys.erase(iterator);
        }
        return true;
    }

    if (pdu.type == PduType::Aspa) {
        const AspaRecord record{pdu.customer_asn, pdu.provider_asns};
        if (pdu.flags == 1) {
            const auto iterator = table.aspas.find(record);
            if (iterator != table.aspas.end()) {
                if (iterator->provider_asns == record.provider_asns) {
                    error = session_error(DiagnosticCode::DuplicateAnnouncement,
                                           WireErrorCode::DuplicateAnnouncement,
                                           "duplicate ASPA announcement for the same Customer AS",
                                           pdu.type);
                    return false;
                }
                table.aspas.erase(iterator);
            }
            table.aspas.insert(record);
        } else {
            const auto iterator = table.aspas.find(record);
            if (iterator == table.aspas.end()) {
                error = session_error(DiagnosticCode::WithdrawalUnknownRecord,
                                      WireErrorCode::WithdrawalOfUnknownRecord,
                                      "ASPA withdrawal does not match an active Customer AS",
                                      pdu.type);
                return false;
            }
            table.aspas.erase(iterator);
        }
        return true;
    }

    error = session_error(DiagnosticCode::UnsupportedPduType, WireErrorCode::UnsupportedPduType,
                         "PDU is not a routable record", pdu.type);
    return false;
}

} // namespace

SessionMachine::SessionMachine(const SessionOptions& options)
    : options_(options), decoder_(options.max_frame_bytes) {
    offered_version_ = static_cast<uint8_t>(options.preferred_version);
    negotiated_version_ = options.preferred_version;
}

std::vector<uint8_t> SessionMachine::begin_full_sync(ProtocolVersion version) {
    offered_version_ = static_cast<uint8_t>(version);
    version_negotiated_ = false;
    negotiated_version_ = version;
    session_bound_ = false;
    session_id_ = 0;
    state_ = SessionState::AwaitingCacheResponse;
    pending_full_sync_ = true;
    discard_batch();

    Pdu query;
    query.protocol_version = static_cast<uint8_t>(version);
    query.type = PduType::ResetQuery;
    query.session_id = 0;
    return encode_pdu(query);
}

std::vector<uint8_t> SessionMachine::begin_serial_query() {
    const uint8_t version = version_negotiated_ ? static_cast<uint8_t>(negotiated_version_)
                                                : offered_version_;
    Pdu query;
    query.protocol_version = version;
    query.type = PduType::SerialQuery;
    query.session_id = session_bound_ ? session_id_ : 0;
    query.serial = has_serial_ ? serial_ : 0;
    state_ = SessionState::AwaitingCacheResponse;
    pending_full_sync_ = false;
    discard_batch();
    return encode_pdu(query);
}

std::vector<uint8_t> SessionMachine::drain_outbound() {
    std::vector<uint8_t> result;
    for (auto& message : outbound_) {
        result.insert(result.end(), message.begin(), message.end());
    }
    outbound_.clear();
    return result;
}

const std::vector<std::vector<uint8_t>>& SessionMachine::outbound_messages() const noexcept {
    return outbound_;
}

std::optional<ProtocolVersion> SessionMachine::negotiated_version() const {
    if (!version_negotiated_) return std::nullopt;
    return negotiated_version_;
}

void SessionMachine::set_now(uint64_t now_seconds) {
    now_seconds_ = now_seconds;
    if (expires_at_ != 0 && now_seconds_ > expires_at_) stale_ = true;
}

void SessionMachine::tick() {
    const int64_t seconds = std::chrono::duration_cast<std::chrono::seconds>(
                                std::chrono::system_clock::now().time_since_epoch())
                                .count();
    set_now(static_cast<uint64_t>(seconds));
}

void SessionMachine::discard_batch() {
    staging_table_.reset();
    staged_operations_.clear();
    if (state_ == SessionState::ReceivingBatch) state_ = SessionState::Idle;
}

void SessionMachine::reset() {
    decoder_.reset();
    outbound_.clear();
    staging_table_.reset();
    staged_operations_.clear();
    state_ = SessionState::Idle;
}

void SessionMachine::queue_outbound(std::vector<uint8_t> message) {
    outbound_.push_back(std::move(message));
}

void SessionMachine::queue_forced_reset() {
    const uint8_t version = version_negotiated_
                                ? static_cast<uint8_t>(negotiated_version_)
                                : offered_version_;
    Pdu query;
    query.protocol_version = version;
    query.type = PduType::ResetQuery;
    query.session_id = 0;
    queue_outbound(encode_pdu(query));
    rollback_batch();
    state_ = SessionState::AwaitingCacheResponse;
    pending_full_sync_ = true;
}

ProtocolError SessionMachine::make_error(DiagnosticCode code, WireErrorCode wire,
                                         std::string message, size_t offset,
                                         std::optional<PduType> type) const {
    return ProtocolError{code, wire, std::move(message), offset, type};
}

HandleResult SessionMachine::fail(ProtocolError error) {
    state_ = SessionState::Failed;
    HandleResult result;
    result.ok = false;
    result.error = std::move(error);
    return result;
}

bool SessionMachine::check_negotiated_version(const Pdu& pdu, ProtocolError& error) const {
    if (!version_negotiated_) return true;
    const uint8_t expected = static_cast<uint8_t>(negotiated_version_);
    if (pdu.protocol_version != expected) {
        error = make_error(DiagnosticCode::UnexpectedProtocolVersion,
                           WireErrorCode::UnexpectedProtocolVersion,
                           "received PDU version differs from negotiated session version", 0,
                           pdu.type);
        return false;
    }
    return true;
}

bool SessionMachine::check_batch_binding(const Pdu& pdu, ProtocolError& error) const {
    if (!session_bound_ || pdu.session_id == session_id_) return true;
    error = make_error(DiagnosticCode::CorruptData, WireErrorCode::CorruptData,
                       "record PDU Session ID differs from the active Cache Response session", 2,
                       pdu.type);
    return false;
}

void SessionMachine::begin_batch(bool full_sync) {
    batch_is_full_sync_ = full_sync;
    if (full_sync) {
        staging_table_ = RouteTable{};
    } else {
        staging_table_ = active_table_;
    }
    staged_operations_.clear();
}

void SessionMachine::rollback_batch() {
    staging_table_.reset();
    staged_operations_.clear();
}

void SessionMachine::commit_batch(const Pdu& end_pdu, size_t operation_count) {
    if (staging_table_) active_table_ = std::move(*staging_table_);
    staging_table_.reset();
    staged_operations_.clear();

    serial_ = end_pdu.serial;
    has_serial_ = true;
    notified_serial_ = end_pdu.serial;

    if (end_pdu.protocol_version != kProtocolVersion0) {
        timers_ = Timers{end_pdu.refresh_interval, end_pdu.retry_interval,
                         end_pdu.expire_interval};
        expires_at_ = now_seconds_ + static_cast<uint64_t>(timers_.expire_interval);
        next_refresh_at_ = now_seconds_ + static_cast<uint64_t>(timers_.refresh_interval);
        stale_ = false;
    } else {
        timers_ = Timers{};
        expires_at_ = 0;
        next_refresh_at_ = now_seconds_ + static_cast<uint64_t>(timers_.refresh_interval);
        stale_ = false;
    }

    state_ = SessionState::Idle;
    pending_full_sync_ = false;
    (void)operation_count;
}

HandleResult SessionMachine::handle_serial_notify(const Pdu& pdu) {
    notified_serial_ = pdu.serial;
    Pdu query;
    query.protocol_version = pdu.protocol_version;
    query.type = PduType::SerialQuery;
    query.session_id = session_bound_ ? session_id_ : 0;
    query.serial = has_serial_ ? serial_ : 0;
    queue_outbound(encode_pdu(query));

    HandleResult result;
    result.notification = true;
    return result;
}

HandleResult SessionMachine::handle_cache_response(const Pdu& pdu) {
    if (!version_negotiated_) {
        negotiated_version_ = static_cast<ProtocolVersion>(pdu.protocol_version);
        version_negotiated_ = true;
        session_id_ = pdu.session_id;
        session_bound_ = true;
        begin_batch(true);
        state_ = SessionState::ReceivingBatch;
        return HandleResult{};
    }

    const bool awaiting_forced_reset =
        state_ == SessionState::AwaitingCacheResponse && pending_full_sync_ && session_bound_;
    if (awaiting_forced_reset) {
        session_id_ = pdu.session_id;
        begin_batch(true);
        state_ = SessionState::ReceivingBatch;
        return HandleResult{};
    }

    if (pdu.session_id != session_id_) {
        rollback_batch();
        queue_forced_reset();
        HandleResult result;
        result.reset_requested = true;
        return result;
    }

    if (state_ == SessionState::ReceivingBatch) {
        return fail(make_error(DiagnosticCode::InvalidRequest, WireErrorCode::InvalidRequest,
                                "Cache Response received before End of Data", 1, pdu.type));
    }

    const bool full_batch = state_ == SessionState::AwaitingCacheResponse
                                ? pending_full_sync_
                                : false;
    begin_batch(full_batch);
    state_ = SessionState::ReceivingBatch;
    return HandleResult{};
}

HandleResult SessionMachine::handle_record(const Pdu& pdu) {
    if (state_ != SessionState::ReceivingBatch || !staging_table_) {
        return fail(make_error(DiagnosticCode::SessionStateError,
                               WireErrorCode::InvalidRequest,
                               "record PDU received outside an open Cache Response batch", 0,
                               pdu.type));
    }

    ProtocolError binding_error;
    if (!check_batch_binding(pdu, binding_error)) return fail(std::move(binding_error));

    ProtocolError apply_error;
    if (!apply_record(*staging_table_, pdu, apply_error)) {
        rollback_batch();
        return fail(std::move(apply_error));
    }

    staged_operations_.push_back(pdu);
    HandleResult result;
    result.staged_operations = staged_operations_.size();
    return result;
}

HandleResult SessionMachine::handle_end_of_data(const Pdu& pdu) {
    if (state_ != SessionState::ReceivingBatch || !staging_table_) {
        return fail(make_error(DiagnosticCode::SessionStateError,
                               WireErrorCode::InvalidRequest,
                               "End of Data received without an open batch", 0, pdu.type));
    }

    ProtocolError binding_error;
    if (!check_batch_binding(pdu, binding_error)) return fail(std::move(binding_error));

    if (has_serial_ && !serial_is_at_or_after(serial_, pdu.serial)) {
        rollback_batch();
        return fail(make_error(DiagnosticCode::SerialRollback, WireErrorCode::CorruptData,
                               "End of Data serial is older than the committed serial under RFC 1982",
                               8, pdu.type));
    }

    const size_t operation_count = staged_operations_.size();
    commit_batch(pdu, operation_count);
    HandleResult result;
    result.batch_committed = true;
    result.staged_operations = operation_count;
    return result;
}

HandleResult SessionMachine::handle_cache_reset(const Pdu& pdu) {
    (void)pdu;
    rollback_batch();
    queue_forced_reset();
    HandleResult result;
    result.reset_requested = true;
    return result;
}

HandleResult SessionMachine::handle_error_report(const Pdu& pdu) {
    const WireErrorCode wire_code = static_cast<WireErrorCode>(pdu.error_code);
    const DiagnosticCode diagnostic = diagnostic_code_for_wire(wire_code);
    return fail(ProtocolError{diagnostic, wire_code,
                              pdu.error_text.empty() ? "cache sent Error Report"
                                                     : ("cache Error Report: " + pdu.error_text),
                              0, pdu.type});
}

HandleResult SessionMachine::handle_pdu(const Pdu& pdu) {
    if (state_ == SessionState::Failed) {
        return fail(make_error(DiagnosticCode::SessionStateError, WireErrorCode::InternalError,
                               "session is failed; call reset before processing more PDUs", 0,
                               pdu.type));
    }

    ProtocolError version_error;
    if (!check_negotiated_version(pdu, version_error)) {
        if (state_ == SessionState::ReceivingBatch) rollback_batch();
        return fail(std::move(version_error));
    }

    if (auto validation = validate_pdu(pdu); validation.has_value()) {
        if (state_ == SessionState::ReceivingBatch) rollback_batch();
        return fail(std::move(*validation));
    }

    switch (pdu.type) {
    case PduType::SerialNotify:
        return handle_serial_notify(pdu);
    case PduType::SerialQuery:
    case PduType::ResetQuery:
        return fail(make_error(DiagnosticCode::InvalidRequest, WireErrorCode::InvalidRequest,
                               "RTR client does not accept router request PDUs from the cache", 1,
                               pdu.type));
    case PduType::CacheResponse:
        return handle_cache_response(pdu);
    case PduType::Ipv4Prefix:
    case PduType::Ipv6Prefix:
    case PduType::RouterKey:
    case PduType::Aspa:
        return handle_record(pdu);
    case PduType::EndOfData:
        return handle_end_of_data(pdu);
    case PduType::CacheReset:
        return handle_cache_reset(pdu);
    case PduType::ErrorReport:
        return handle_error_report(pdu);
    }

    return fail(make_error(DiagnosticCode::UnsupportedPduType, WireErrorCode::UnsupportedPduType,
                           "unsupported PDU type", 1, pdu.type));
}

HandleResult SessionMachine::push_bytes(const uint8_t* data, size_t size) {
    decoder_.push(data, size);
    HandleResult last;

    while (true) {
        DecodeOutcome outcome = decoder_.poll();
        if (outcome.status == DecodeOutcome::Status::NeedMore) return last;

        if (outcome.status == DecodeOutcome::Status::Error) {
            if (state_ == SessionState::ReceivingBatch) rollback_batch();
            state_ = SessionState::Failed;
            HandleResult result;
            result.ok = false;
            result.error = std::move(outcome.error);
            return result;
        }

        HandleResult result = handle_pdu(outcome.pdu);
        if (!result.ok) return result;
        last = std::move(result);
    }
}

HandleResult SessionMachine::push_bytes(const std::vector<uint8_t>& data) {
    return push_bytes(data.empty() ? nullptr : data.data(), data.size());
}

} // namespace rpki_rtr
