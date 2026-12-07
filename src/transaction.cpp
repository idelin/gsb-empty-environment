#include "calypso/transaction.hpp"

namespace calypso {

std::uint64_t TransactionBuffer::stage(RecordMutation mutation) {
    if (state_ != TransactionState::Active) {
        throw CalypsoError(ErrorCode::SessionClosed, "transaction buffer is not active");
    }
    mutation.sequence = next_sequence_++;
    mutations_.push_back(std::move(mutation));
    return mutations_.back().sequence;
}

void TransactionBuffer::commit() {
    if (state_ != TransactionState::Active) {
        throw CalypsoError(ErrorCode::TransactionFailed, "transaction is already finalized");
    }
    state_ = TransactionState::Committed;
}

void TransactionBuffer::rollback() {
    for (RecordMutation& mutation : mutations_) {
        secureWipe(mutation.payload);
        secureWipe(mutation.command_wire);
        secureWipe(mutation.response_wire);
    }
    mutations_.clear();
    state_ = TransactionState::RolledBack;
}

}  // namespace calypso
