#pragma once

#include "mvcc/xid.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace mvcc {

enum class TransactionStatus : std::uint8_t {
    Unknown = 0,
    InProgress = 1,
    Committed = 2,
    Aborted = 3,
    SubCommitted = 4,
    Frozen = 5,
};

using XidStatus = TransactionStatus;

inline constexpr bool IsCommittedStatus(TransactionStatus status) noexcept
{
    return status == TransactionStatus::Committed ||
        status == TransactionStatus::SubCommitted ||
        status == TransactionStatus::Frozen;
}

inline constexpr bool IsFinishedStatus(TransactionStatus status) noexcept
{
    return IsCommittedStatus(status) || status == TransactionStatus::Aborted;
}

inline constexpr bool IsMaybeRunningStatus(TransactionStatus status) noexcept
{
    return status == TransactionStatus::InProgress ||
        status == TransactionStatus::Unknown;
}

class Clog {
public:
    void SetStatus(Xid xid, TransactionStatus status);
    TransactionStatus GetStatus(Xid xid) const;
    bool HasStatus(Xid xid) const;
    bool RemoveStatus(Xid xid);
    std::size_t Size() const;

    bool IsCommitted(Xid xid) const
    {
        return IsCommittedStatus(GetStatus(xid));
    }

    bool IsAborted(Xid xid) const
    {
        return GetStatus(xid) == TransactionStatus::Aborted;
    }

    bool IsInProgress(Xid xid) const
    {
        return GetStatus(xid) == TransactionStatus::InProgress;
    }

private:
    mutable std::mutex mutex_;
    std::unordered_map<Xid, TransactionStatus> statuses_;
};

const char* TransactionStatusName(TransactionStatus status) noexcept;

}  // namespace mvcc
