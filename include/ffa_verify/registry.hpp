#pragma once

#include "ffa_verify/descriptor.hpp"

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace ffa_verify {

struct RetrieveRequest {
    uint64_t handle = 0;
    uint64_t tag = 0;
    uint16_t endpoint_id = 0;
    DataAccess requested_data = DataAccess::ReadOnly;
    bool requested_execute = false;
};

struct RelinquishRequest {
    uint64_t handle = 0;
    uint16_t endpoint_id = 0;
};

struct ReclaimRequest {
    uint64_t handle = 0;
    uint16_t caller_id = 0;
};

struct SubmitOutcome {
    Status status;
    uint64_t handle = 0;

    bool ok() const noexcept { return status.ok(); }
};

struct EndpointRuntimeState {
    AccessPermission granted;
    bool retrieved = false;
    bool relinquished = false;
    uint32_t retrieval_count = 0;
};

struct TransactionRecord {
    uint64_t handle = 0;
    TransactionKind kind = TransactionKind::Share;
    uint16_t sender_id = 0;
    uint64_t tag = 0;
    uint16_t owner_id = 0;
    bool ownership_transferred = false;
    bool reclaimed = false;
    std::vector<AddressRange> ranges;
    std::vector<EndpointRuntimeState> endpoints;
    MemoryTransaction descriptor;
};

class MemoryRegistry {
public:
    MemoryRegistry() = default;
    explicit MemoryRegistry(VerificationPolicy policy) : policy_(policy) {}

    SubmitOutcome submit(const MemoryTransaction& transaction,
                         TransactionKind kind);
    SubmitOutcome submit_bytes(const void* data, std::size_t size,
                               TransactionKind kind);

    Status retrieve(const RetrieveRequest& request);
    Status relinquish(const RelinquishRequest& request);
    Status reclaim(const ReclaimRequest& request);

    const TransactionRecord* find(uint64_t handle) const;
    bool sender_access_allowed(uint64_t handle) const;
    std::size_t active_transaction_count() const;

private:
    Status check_overlap(const MemoryTransaction& transaction,
                         TransactionKind kind) const;
    TransactionRecord* find_mutable(uint64_t handle);

    VerificationPolicy policy_{};
    std::unordered_map<uint64_t, TransactionRecord> records_;
    uint64_t next_allocated_handle_ = 0x10000000ULL;
};

}  // namespace ffa_verify
