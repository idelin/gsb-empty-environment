#include "mvcc/clog.hpp"

#include <stdexcept>

namespace mvcc {

namespace {

TransactionStatus ReservedXidStatus(Xid xid) noexcept
{
    switch (xid) {
    case kInvalidXid:
        return TransactionStatus::Unknown;
    case kBootstrapXid:
        return TransactionStatus::Committed;
    case kFrozenXid:
        return TransactionStatus::Frozen;
    default:
        return TransactionStatus::Unknown;
    }
}

}  // namespace

void Clog::SetStatus(Xid xid, TransactionStatus status)
{
    if (xid == kInvalidXid) {
        throw std::invalid_argument("CLOG cannot assign a status to InvalidXid");
    }
    if (status == TransactionStatus::Unknown) {
        throw std::invalid_argument("CLOG cannot store Unknown as a concrete status");
    }

    std::lock_guard<std::mutex> guard(mutex_);
    statuses_[xid] = status;
}

TransactionStatus Clog::GetStatus(Xid xid) const
{
    if (xid <= kFrozenXid) {
        return ReservedXidStatus(xid);
    }

    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = statuses_.find(xid);
    if (found == statuses_.end()) {
        return TransactionStatus::Unknown;
    }
    return found->second;
}

bool Clog::HasStatus(Xid xid) const
{
    if (xid <= kFrozenXid) {
        return xid != kInvalidXid;
    }

    std::lock_guard<std::mutex> guard(mutex_);
    return statuses_.find(xid) != statuses_.end();
}

bool Clog::RemoveStatus(Xid xid)
{
    if (xid <= kFrozenXid) {
        return false;
    }

    std::lock_guard<std::mutex> guard(mutex_);
    return statuses_.erase(xid) != 0U;
}

std::size_t Clog::Size() const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return statuses_.size();
}

const char* TransactionStatusName(TransactionStatus status) noexcept
{
    switch (status) {
    case TransactionStatus::Unknown:
        return "unknown";
    case TransactionStatus::InProgress:
        return "in-progress";
    case TransactionStatus::Committed:
        return "committed";
    case TransactionStatus::Aborted:
        return "aborted";
    case TransactionStatus::SubCommitted:
        return "sub-committed";
    case TransactionStatus::Frozen:
        return "frozen";
    }
    return "unknown";
}

}  // namespace mvcc
