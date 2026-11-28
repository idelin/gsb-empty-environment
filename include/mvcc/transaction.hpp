#pragma once

#include "mvcc/clog.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <set>
#include <vector>

namespace mvcc {

struct Snapshot {
    Xid xmin = kFirstNormalXid;
    Xid xmax = kFirstNormalXid;
    std::vector<Xid> in_progress;

    [[nodiscard]] bool Contains(Xid xid) const noexcept;
    [[nodiscard]] bool IsVisible(
        Xid xid,
        const Clog& clog,
        Xid self = kInvalidXid) const;
};

class TransactionManager {
public:
    explicit TransactionManager(Xid next_xid = kFirstNormalXid);

    Xid Begin();
    void Commit(Xid xid);
    void Abort(Xid xid);

    [[nodiscard]] bool IsActive(Xid xid) const;
    [[nodiscard]] bool IsInProgress(Xid xid) const;
    [[nodiscard]] Snapshot GetSnapshot(Xid self = kInvalidXid) const;
    [[nodiscard]] Xid OldestActiveXid() const;
    [[nodiscard]] std::vector<Xid> ActiveTransactions() const;

    [[nodiscard]] Xid NextXid() const;
    [[nodiscard]] std::uint32_t ActiveCount() const;

    // Simulates the passage of normal transaction IDs without allocating or
    // recording each transaction. This is the mechanism used to exercise a
    // complete 2^32 wrap or a multi-billion-transaction freeze horizon.
    void AdvanceNextXid(std::uint64_t skipped_transactions);
    void SetNextXid(Xid next_xid);

    [[nodiscard]] Clog& GetClog() noexcept { return clog_; }
    [[nodiscard]] const Clog& GetClog() const noexcept { return clog_; }

private:
    mutable std::mutex mutex_;
    Clog clog_;
    Xid next_xid_;
    std::set<Xid> active_;
};

}  // namespace mvcc
