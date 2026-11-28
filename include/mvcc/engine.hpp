#pragma once

#include "mvcc/clog.hpp"
#include "mvcc/heap.hpp"
#include "mvcc/multixact.hpp"
#include "mvcc/transaction.hpp"

#include <cstdint>
#include <stdexcept>
#include <string>

namespace mvcc {

struct AntiWraparoundPolicy {
    std::uint32_t hard_limit = kMaxXidAge;
    std::uint32_t safety_margin = 0U;

    [[nodiscard]] std::uint32_t EffectiveLimit() const noexcept
    {
        return safety_margin >= hard_limit ? 0U : hard_limit - safety_margin;
    }

    [[nodiscard]] bool WouldBlock(Xid relfrozenxid, Xid next_xid) const noexcept
    {
        return XidAge(relfrozenxid, next_xid) >= EffectiveLimit();
    }
};

class AntiWraparoundError : public std::runtime_error {
public:
    AntiWraparoundError(Xid relfrozenxid, Xid next_xid, std::uint32_t age);

    [[nodiscard]] Xid RelFrozenXid() const noexcept { return relfrozenxid_; }
    [[nodiscard]] Xid NextXid() const noexcept { return next_xid_; }
    [[nodiscard]] std::uint32_t Age() const noexcept { return age_; }

private:
    Xid relfrozenxid_;
    Xid next_xid_;
    std::uint32_t age_;
};

struct EngineConfig {
    Xid first_next_xid = kFirstNormalXid;
    Xid relfrozenxid = kFirstNormalXid;
    std::uint32_t page_capacity = 64U;
    std::uint32_t freeze_min_age = 50'000'000U;
    AntiWraparoundPolicy anti_wraparound;
};

class MvccEngine {
public:
    explicit MvccEngine(EngineConfig config = {});

    Xid BeginReadTransaction();
    Xid BeginWriteTransaction();
    Xid Begin(bool read_only = false);

    void Commit(Xid xid);
    void Abort(Xid xid);

    [[nodiscard]] Snapshot GetSnapshot(Xid self = kInvalidXid) const;
    [[nodiscard]] bool IsActive(Xid xid) const;

    TupleId Insert(Xid xid, std::string data);
    TupleId Update(
        Xid xid,
        TupleId old_tuple,
        std::string new_data,
        WriteResult* result = nullptr);
    WriteResult Delete(Xid xid, TupleId tuple);

    LockResult Lock(Xid xid, TupleId tuple, LockMode mode);
    LockResult LockForUpdate(Xid xid, TupleId tuple);
    LockResult LockForShare(Xid xid, TupleId tuple);
    LockResult LockForKeyShare(Xid xid, TupleId tuple);
    LockResult LockForNoKeyUpdate(Xid xid, TupleId tuple);

    [[nodiscard]] bool IsVisible(
        Xid self,
        TupleId tuple,
        const Snapshot& snapshot) const;
    [[nodiscard]] bool IsVisible(Xid self, TupleId tuple) const;
    [[nodiscard]] XmaxResolution ResolveXmax(TupleId tuple) const;

    VacuumStats Vacuum();
    VacuumStats VacuumFreeze();
    VacuumStats Vacuum(const VacuumOptions& options);

    [[nodiscard]] Xid NextXid() const;
    [[nodiscard]] Xid RelFrozenXid() const;
    [[nodiscard]] Xid OldestXmin() const;
    [[nodiscard]] std::uint32_t FrozenAge() const;
    [[nodiscard]] bool IsWriteBlocked() const;
    [[nodiscard]] Xid RequireWriteTransaction();

    // Test/simulation hook: skips transaction IDs without recording CLOG
    // statuses. Existing rows and active transactions are left untouched.
    void AdvanceNextXid(std::uint64_t skipped_transactions);

    [[nodiscard]] Clog& GetClog() noexcept { return txns_.GetClog(); }
    [[nodiscard]] const Clog& GetClog() const noexcept { return txns_.GetClog(); }
    [[nodiscard]] TransactionManager& Transactions() noexcept { return txns_; }
    [[nodiscard]] const TransactionManager& Transactions() const noexcept { return txns_; }
    [[nodiscard]] MultiXactManager& MultiXacts() noexcept { return multixacts_; }
    [[nodiscard]] const MultiXactManager& MultiXacts() const noexcept { return multixacts_; }
    [[nodiscard]] HeapTable& Heap() noexcept { return heap_; }
    [[nodiscard]] const HeapTable& Heap() const noexcept { return heap_; }
    [[nodiscard]] const AntiWraparoundPolicy& WraparoundPolicy() const noexcept
    {
        return policy_;
    }

private:
    [[nodiscard]] Xid ComputeFreezeLimit(bool freeze, Xid oldest_xmin) const;

    AntiWraparoundPolicy policy_;
    std::uint32_t freeze_min_age_;
    TransactionManager txns_;
    MultiXactManager multixacts_;
    HeapTable heap_;
};

}  // namespace mvcc
