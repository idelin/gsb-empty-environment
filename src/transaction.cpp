#include "mvcc/transaction.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace mvcc {

bool Snapshot::Contains(Xid xid) const noexcept
{
    return std::find(in_progress.begin(), in_progress.end(), xid) != in_progress.end();
}

bool Snapshot::IsVisible(Xid xid, const Clog& clog, Xid self) const
{
    if (xid == kInvalidXid) {
        return false;
    }
    if (xid == self) {
        return true;
    }
    if (xid == kFrozenXid || xid == kBootstrapXid) {
        return true;
    }
    if (xid == xmax || XidFollows(xid, xmax)) {
        return false;
    }
    if (Contains(xid)) {
        return false;
    }
    return clog.IsCommitted(xid);
}

TransactionManager::TransactionManager(Xid next_xid)
    : next_xid_(NormalizeNormalXid(next_xid))
{
}

Xid TransactionManager::Begin()
{
    std::lock_guard<std::mutex> guard(mutex_);

    const Xid xid = NormalizeNormalXid(next_xid_);
    if (active_.find(xid) != active_.end()) {
        throw std::overflow_error("transaction ID space exhausted before CLOG cleanup");
    }

    next_xid_ = NextNormalXid(xid);
    active_.insert(xid);
    clog_.SetStatus(xid, TransactionStatus::InProgress);
    return xid;
}

void TransactionManager::Commit(Xid xid)
{
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = active_.find(xid);
    if (found == active_.end()) {
        throw std::invalid_argument(
            "cannot commit transaction " + std::to_string(xid) + ": not active");
    }

    active_.erase(found);
    clog_.SetStatus(xid, TransactionStatus::Committed);
}

void TransactionManager::Abort(Xid xid)
{
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = active_.find(xid);
    if (found == active_.end()) {
        throw std::invalid_argument(
            "cannot abort transaction " + std::to_string(xid) + ": not active");
    }

    active_.erase(found);
    clog_.SetStatus(xid, TransactionStatus::Aborted);
}

bool TransactionManager::IsActive(Xid xid) const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return active_.find(xid) != active_.end();
}

bool TransactionManager::IsInProgress(Xid xid) const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return active_.find(xid) != active_.end() &&
        clog_.GetStatus(xid) == TransactionStatus::InProgress;
}

Snapshot TransactionManager::GetSnapshot(Xid self) const
{
    std::lock_guard<std::mutex> guard(mutex_);

    Snapshot snapshot;
    snapshot.xmax = next_xid_;
    snapshot.in_progress.reserve(active_.size());

    bool have_xmin = false;
    for (const Xid xid : active_) {
        snapshot.in_progress.push_back(xid);
        if (!have_xmin || XidPrecedes(xid, snapshot.xmin)) {
            snapshot.xmin = xid;
            have_xmin = true;
        }
    }

    if (!have_xmin) {
        snapshot.xmin = snapshot.xmax;
    }

    (void)self;
    return snapshot;
}

Xid TransactionManager::OldestActiveXid() const
{
    std::lock_guard<std::mutex> guard(mutex_);

    bool have_oldest = false;
    Xid oldest = next_xid_;
    for (const Xid xid : active_) {
        if (!have_oldest || XidPrecedes(xid, oldest)) {
            oldest = xid;
            have_oldest = true;
        }
    }
    return have_oldest ? oldest : next_xid_;
}

std::vector<Xid> TransactionManager::ActiveTransactions() const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return std::vector<Xid>(active_.begin(), active_.end());
}

Xid TransactionManager::NextXid() const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return next_xid_;
}

std::uint32_t TransactionManager::ActiveCount() const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return static_cast<std::uint32_t>(active_.size());
}

void TransactionManager::AdvanceNextXid(std::uint64_t skipped_transactions)
{
    constexpr std::uint64_t kNormalXidCount = 0x100000000ULL - 3ULL;

    std::lock_guard<std::mutex> guard(mutex_);
    const std::uint64_t current =
        static_cast<std::uint64_t>(next_xid_ - kFirstNormalXid);
    const std::uint64_t advanced =
        (current + (skipped_transactions % kNormalXidCount)) % kNormalXidCount;
    next_xid_ = static_cast<Xid>(advanced + static_cast<std::uint64_t>(kFirstNormalXid));
}

void TransactionManager::SetNextXid(Xid next_xid)
{
    std::lock_guard<std::mutex> guard(mutex_);
    const Xid normalized = NormalizeNormalXid(next_xid);
    if (active_.find(normalized) != active_.end()) {
        throw std::invalid_argument("next transaction ID is active");
    }
    next_xid_ = normalized;
}

}  // namespace mvcc
