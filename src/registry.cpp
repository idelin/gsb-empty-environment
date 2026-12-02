#include "ffa_verify/registry.hpp"

#include <limits>
#include <utility>

namespace ffa_verify {

namespace {

std::vector<AddressRange> flatten_ranges(const MemoryTransaction& transaction) {
    std::vector<AddressRange> ranges;
    for (const EndpointAccess& endpoint : transaction.endpoints) {
        ranges.insert(ranges.end(), endpoint.region.ranges.begin(),
                      endpoint.region.ranges.end());
    }
    return ranges;
}

Status validate_retrieve_request(const RetrieveRequest& request) {
    if (request.requested_data == DataAccess::None) {
        return Status::failure(ErrorCode::InvalidRequest,
                              "retrieve request must specify read or write access");
    }
    if (request.requested_data == DataAccess::ReadWrite &&
        request.requested_execute) {
        return Status::failure(ErrorCode::WriteExecuteCombination,
                               "retrieve request asks for writable executable memory");
    }
    if (request.handle == 0U) {
        return Status::failure(ErrorCode::InvalidRequest,
                               "retrieve request has no handle");
    }
    return Status::success();
}

}  // namespace

SubmitOutcome MemoryRegistry::submit(const MemoryTransaction& transaction,
                                     TransactionKind kind) {
    Status verified = verify_transaction(transaction, kind, policy_);
    if (!verified.ok()) return {std::move(verified), 0U};

    uint64_t handle = transaction.handle;
    if (handle == 0U) {
        do {
            handle = next_allocated_handle_++;
        } while (records_.find(handle) != records_.end());
    } else if (records_.find(handle) != records_.end()) {
        return {Status::failure(ErrorCode::HandleAlreadyExists,
                                "handle 0x" + std::to_string(handle) +
                                    " is already registered"),
                0U};
    } else if (handle == std::numeric_limits<uint64_t>::max()) {
        return {Status::failure(ErrorCode::InvalidHeader,
                                "FFA_HANDLE_INVALID cannot be used"),
                0U};
    }

    Status overlap_status = check_overlap(transaction, kind);
    if (!overlap_status.ok()) return {std::move(overlap_status), 0U};

    TransactionRecord record;
    record.handle = handle;
    record.kind = kind;
    record.sender_id = transaction.sender_id;
    record.tag = transaction.tag;
    record.descriptor = transaction;
    record.ranges = flatten_ranges(transaction);

    if (kind == TransactionKind::Donate) {
        record.owner_id = transaction.endpoints.front().permission.endpoint_id;
        record.ownership_transferred = true;
    } else {
        record.owner_id = transaction.sender_id;
    }

    record.endpoints.reserve(transaction.endpoints.size());
    for (const EndpointAccess& endpoint : transaction.endpoints) {
        EndpointRuntimeState state;
        state.granted = endpoint.permission;
        record.endpoints.push_back(state);
    }

    records_.emplace(handle, std::move(record));
    return {Status::success(), handle};
}

SubmitOutcome MemoryRegistry::submit_bytes(const void* data, std::size_t size,
                                           TransactionKind kind) {
    ParseResult parsed = parse_and_verify(data, size, kind, policy_);
    if (!parsed.ok()) return {std::move(parsed.status), 0U};
    return submit(parsed.transaction, kind);
}

Status MemoryRegistry::retrieve(const RetrieveRequest& request) {
    Status request_status = validate_retrieve_request(request);
    if (!request_status.ok()) return request_status;

    TransactionRecord* record = find_mutable(request.handle);
    if (record == nullptr) {
        return Status::failure(ErrorCode::HandleNotFound,
                               "no transaction for handle 0x" +
                                   std::to_string(request.handle));
    }
    if (record->reclaimed) {
        return Status::failure(ErrorCode::ReclaimStateInvalid,
                               "transaction handle was already reclaimed");
    }
    if (request.tag != record->tag) {
        return Status::failure(ErrorCode::TagMismatch,
                               "retrieve tag does not match cached transaction tag");
    }

    EndpointRuntimeState* endpoint_state = nullptr;
    for (EndpointRuntimeState& state : record->endpoints) {
        if (state.granted.endpoint_id == request.endpoint_id) {
            endpoint_state = &state;
            break;
        }
    }
    if (endpoint_state == nullptr) {
        return Status::failure(ErrorCode::EndpointNotAuthorized,
                               "endpoint 0x" +
                                   std::to_string(request.endpoint_id) +
                                   " is not a receiver in this transaction");
    }

    AccessPermission requested;
    requested.endpoint_id = request.endpoint_id;
    requested.data_raw = static_cast<uint8_t>(request.requested_data);
    requested.executable = request.requested_execute;
    requested.flags_raw = request.requested_execute ? kAccessFlagsExecute : 0U;

    if (!endpoint_state->granted.covers(requested)) {
        return Status::failure(ErrorCode::PermissionSubsetViolation,
                               "requested permissions are not a subset of granted permissions");
    }

    endpoint_state->retrieved = true;
    endpoint_state->relinquished = false;
    ++endpoint_state->retrieval_count;
    return Status::success();
}

Status MemoryRegistry::relinquish(const RelinquishRequest& request) {
    TransactionRecord* record = find_mutable(request.handle);
    if (record == nullptr) {
        return Status::failure(ErrorCode::HandleNotFound,
                               "no transaction for handle 0x" +
                                   std::to_string(request.handle));
    }
    if (record->reclaimed) {
        return Status::failure(ErrorCode::ReclaimStateInvalid,
                               "transaction handle was already reclaimed");
    }

    EndpointRuntimeState* endpoint_state = nullptr;
    for (EndpointRuntimeState& state : record->endpoints) {
        if (state.granted.endpoint_id == request.endpoint_id) {
            endpoint_state = &state;
            break;
        }
    }
    if (endpoint_state == nullptr) {
        return Status::failure(ErrorCode::EndpointNotAuthorized,
                               "endpoint 0x" +
                                   std::to_string(request.endpoint_id) +
                                   " is not a receiver in this transaction");
    }
    if (!endpoint_state->retrieved) {
        return Status::failure(ErrorCode::RelinquishStateInvalid,
                               "endpoint has not successfully retrieved the region");
    }
    if (endpoint_state->relinquished) {
        return Status::failure(ErrorCode::RelinquishStateInvalid,
                               "endpoint already relinquished the region");
    }

    endpoint_state->relinquished = true;
    return Status::success();
}

Status MemoryRegistry::reclaim(const ReclaimRequest& request) {
    TransactionRecord* record = find_mutable(request.handle);
    if (record == nullptr) {
        return Status::failure(ErrorCode::HandleNotFound,
                               "no transaction for handle 0x" +
                                   std::to_string(request.handle));
    }
    if (record->reclaimed) {
        return Status::failure(ErrorCode::ReclaimStateInvalid,
                               "transaction was already reclaimed");
    }

    if (request.caller_id != record->owner_id) {
        if (record->kind == TransactionKind::Donate &&
            request.caller_id == record->sender_id) {
            return Status::failure(
                ErrorCode::OwnershipTransferred,
                "donate permanently transferred ownership to the receiver");
        }
        return Status::failure(ErrorCode::InvalidCaller,
                               "only the current owner may reclaim the handle");
    }

    for (const EndpointRuntimeState& state : record->endpoints) {
        if (state.retrieved && !state.relinquished) {
            return Status::failure(
                ErrorCode::ReclaimBeforeRelinquish,
                "retrieved endpoint 0x" +
                    std::to_string(state.granted.endpoint_id) +
                    " has not relinquished the region");
        }
    }

    record->reclaimed = true;
    return Status::success();
}

const TransactionRecord* MemoryRegistry::find(uint64_t handle) const {
    auto iterator = records_.find(handle);
    return iterator == records_.end() ? nullptr : &iterator->second;
}

TransactionRecord* MemoryRegistry::find_mutable(uint64_t handle) {
    auto iterator = records_.find(handle);
    return iterator == records_.end() ? nullptr : &iterator->second;
}

bool MemoryRegistry::sender_access_allowed(uint64_t handle) const {
    const TransactionRecord* record = find(handle);
    if (record == nullptr) return false;
    if (record->kind == TransactionKind::Share) return true;
    if (record->kind == TransactionKind::Donate) return false;
    return record->reclaimed;
}

std::size_t MemoryRegistry::active_transaction_count() const {
    std::size_t count = 0;
    for (const auto& entry : records_) {
        if (!entry.second.reclaimed) ++count;
    }
    return count;
}

Status MemoryRegistry::check_overlap(const MemoryTransaction& transaction,
                                     TransactionKind kind) const {
    std::vector<AddressRange> new_ranges = flatten_ranges(transaction);
    const bool new_is_exclusive =
        kind == TransactionKind::Lend || kind == TransactionKind::Donate;

    for (const auto& entry : records_) {
        const TransactionRecord& existing = entry.second;
        if (existing.reclaimed) continue;

        const bool existing_is_exclusive =
            existing.kind == TransactionKind::Lend ||
            existing.kind == TransactionKind::Donate;
        if (!existing_is_exclusive && !new_is_exclusive) continue;

        if (ranges_overlap(existing.ranges, new_ranges)) {
            return Status::failure(
                ErrorCode::OverlappingActiveMemory,
                std::string(transaction_kind_name(kind)) +
                    " ranges overlap active handle 0x" +
                    std::to_string(existing.handle) + " (" +
                    transaction_kind_name(existing.kind) + ")");
        }
    }
    return Status::success();
}

}  // namespace ffa_verify
