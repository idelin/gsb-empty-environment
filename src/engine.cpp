#include "mvcc/engine.hpp"

#include <string>
#include <utility>

namespace mvcc {

AntiWraparoundError::AntiWraparoundError(
    Xid relfrozenxid,
    Xid next_xid,
    std::uint32_t age)
    : std::runtime_error(
          "anti-wraparound guard blocked a write transaction: age(" +
          std::to_string(relfrozenxid) + ", " + std::to_string(next_xid) +
          ") = " + std::to_string(age) +
          " reached the safety limit; run VACUUM FREEZE"),
      relfrozenxid_(relfrozenxid),
      next_xid_(next_xid),
      age_(age)
{
}

MvccEngine::MvccEngine(EngineConfig config)
    : policy_(config.anti_wraparound),
      freeze_min_age_(config.freeze_min_age),
      txns_(config.first_next_xid),
      multixacts_(),
      heap_(
          txns_.GetClog(),
          multixacts_,
          config.page_capacity,
          config.relfrozenxid)
{
}

Xid MvccEngine::BeginReadTransaction()
{
    return Begin(true);
}

Xid MvccEngine::BeginWriteTransaction()
{
    return Begin(false);
}

Xid MvccEngine::Begin(bool read_only)
{
    if (!read_only && IsWriteBlocked()) {
        throw AntiWraparoundError(
            heap_.RelFrozenXid(),
            txns_.NextXid(),
            FrozenAge());
    }
    return txns_.Begin();
}

void MvccEngine::Commit(Xid xid)
{
    txns_.Commit(xid);
}

void MvccEngine::Abort(Xid xid)
{
    txns_.Abort(xid);
}

Snapshot MvccEngine::GetSnapshot(Xid self) const
{
    return txns_.GetSnapshot(self);
}

bool MvccEngine::IsActive(Xid xid) const
{
    return txns_.IsActive(xid);
}

TupleId MvccEngine::Insert(Xid xid, std::string data)
{
    return heap_.Insert(xid, std::move(data));
}

TupleId MvccEngine::Update(
    Xid xid,
    TupleId old_tuple,
    std::string new_data,
    WriteResult* result)
{
    return heap_.Update(xid, old_tuple, std::move(new_data), result);
}

WriteResult MvccEngine::Delete(Xid xid, TupleId tuple)
{
    return heap_.Delete(xid, tuple);
}

LockResult MvccEngine::Lock(Xid xid, TupleId tuple, LockMode mode)
{
    return heap_.Lock(xid, tuple, mode);
}

LockResult MvccEngine::LockForUpdate(Xid xid, TupleId tuple)
{
    return heap_.LockForUpdate(xid, tuple);
}

LockResult MvccEngine::LockForShare(Xid xid, TupleId tuple)
{
    return heap_.LockForShare(xid, tuple);
}

LockResult MvccEngine::LockForKeyShare(Xid xid, TupleId tuple)
{
    return heap_.LockForKeyShare(xid, tuple);
}

LockResult MvccEngine::LockForNoKeyUpdate(Xid xid, TupleId tuple)
{
    return heap_.LockForNoKeyUpdate(xid, tuple);
}

bool MvccEngine::IsVisible(
    Xid self,
    TupleId tuple,
    const Snapshot& snapshot) const
{
    return heap_.IsVisible(tuple, self, snapshot);
}

bool MvccEngine::IsVisible(Xid self, TupleId tuple) const
{
    return IsVisible(self, tuple, GetSnapshot(self));
}

XmaxResolution MvccEngine::ResolveXmax(TupleId tuple) const
{
    return heap_.ResolveXmax(tuple);
}

Xid MvccEngine::ComputeFreezeLimit(bool freeze, Xid oldest_xmin) const
{
    const Xid next = txns_.NextXid();
    if (freeze) {
        return next;
    }

    Xid candidate = NormalizeNormalXid(
        static_cast<Xid>(next - freeze_min_age_));
    if (!XidPrecedes(candidate, oldest_xmin)) {
        candidate = oldest_xmin;
    }
    return NormalizeNormalXid(candidate);
}

VacuumStats MvccEngine::Vacuum()
{
    const Xid oldest = txns_.OldestActiveXid();
    const Xid next = txns_.NextXid();
    VacuumOptions options;
    options.oldest_xmin = oldest;
    options.freeze_limit = ComputeFreezeLimit(false, oldest);
    options.next_xid = next;
    options.freeze = false;
    return heap_.Vacuum(options);
}

VacuumStats MvccEngine::VacuumFreeze()
{
    const Xid oldest = txns_.OldestActiveXid();
    const Xid next = txns_.NextXid();
    VacuumOptions options;
    options.oldest_xmin = oldest;
    options.freeze_limit = ComputeFreezeLimit(true, oldest);
    options.next_xid = next;
    options.freeze = true;
    return heap_.Vacuum(options);
}

VacuumStats MvccEngine::Vacuum(const VacuumOptions& options)
{
    return heap_.Vacuum(options);
}

Xid MvccEngine::NextXid() const
{
    return txns_.NextXid();
}

Xid MvccEngine::RelFrozenXid() const
{
    return heap_.RelFrozenXid();
}

Xid MvccEngine::OldestXmin() const
{
    return txns_.OldestActiveXid();
}

std::uint32_t MvccEngine::FrozenAge() const
{
    return XidAge(heap_.RelFrozenXid(), txns_.NextXid());
}

bool MvccEngine::IsWriteBlocked() const
{
    return policy_.WouldBlock(heap_.RelFrozenXid(), txns_.NextXid());
}

Xid MvccEngine::RequireWriteTransaction()
{
    return BeginWriteTransaction();
}

void MvccEngine::AdvanceNextXid(std::uint64_t skipped_transactions)
{
    txns_.AdvanceNextXid(skipped_transactions);
}

}  // namespace mvcc
