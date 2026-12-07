#pragma once

#include <cstdint>
#include <vector>

#include "calypso/common.hpp"

namespace calypso {

enum class RecordOperation {
    Read,
    Update,
    Append,
    Decrease
};

enum class TransactionState {
    Active,
    Committed,
    RolledBack
};

struct RecordMutation {
    RecordOperation operation = RecordOperation::Update;
    Byte file_id = 0;
    Byte record_number = 0;
    Bytes payload;
    std::uint32_t amount = 0;
    std::uint64_t sequence = 0;
    Bytes command_wire;
    Bytes response_wire;
};

// Host-side write staging area. Pending mutations are never readable as
// committed data and are discarded on abort/failure.
class TransactionBuffer {
public:
    std::uint64_t stage(RecordMutation mutation);

    const std::vector<RecordMutation>& mutations() const noexcept { return mutations_; }
    std::size_t size() const noexcept { return mutations_.size(); }
    bool empty() const noexcept { return mutations_.empty(); }
    TransactionState state() const noexcept { return state_; }

    void commit();
    void rollback();

private:
    std::vector<RecordMutation> mutations_;
    TransactionState state_ = TransactionState::Active;
    std::uint64_t next_sequence_ = 1;
};

}  // namespace calypso
