#include "mvcc/heap.hpp"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace mvcc {

namespace {

bool AllLockMembers(const std::vector<MultiXactMember>& members) noexcept
{
    return std::all_of(
        members.begin(),
        members.end(),
        [](const MultiXactMember& member) {
            return IsLockOnlyMode(member.mode);
        });
}

bool HasDeleterMember(const std::vector<MultiXactMember>& members) noexcept
{
    return std::any_of(
        members.begin(),
        members.end(),
        [](const MultiXactMember& member) {
            return IsDeleterMode(member.mode);
        });
}

bool HasSameMember(
    const std::vector<MultiXactMember>& members,
    const std::vector<MultiXactMember>& other) noexcept
{
    if (members.size() != other.size()) {
        return false;
    }
    for (std::size_t index = 0; index < members.size(); ++index) {
        if (!(members[index] == other[index])) {
            return false;
        }
    }
    return true;
}

}  // namespace

HeapTable::HeapTable(
    const Clog& clog,
    MultiXactManager& multixacts,
    std::uint32_t page_capacity,
    Xid relfrozenxid)
    : clog_(clog),
      multixacts_(multixacts),
      page_capacity_(page_capacity),
      relfrozenxid_(NormalizeNormalXid(relfrozenxid))
{
    if (page_capacity_ == 0U) {
        throw std::invalid_argument("heap page capacity must be greater than zero");
    }
}

HeapTuple* HeapTable::FindTuple(TupleId tuple)
{
    if (tuple.page >= pages_.size()) {
        return nullptr;
    }
    HeapPage& page = pages_[tuple.page];
    if (tuple.slot >= page.tuples.size()) {
        return nullptr;
    }
    std::optional<HeapTuple>& slot = page.tuples[tuple.slot];
    return slot.has_value() ? &slot.value() : nullptr;
}

const HeapTuple* HeapTable::FindTuple(TupleId tuple) const
{
    if (tuple.page >= pages_.size()) {
        return nullptr;
    }
    const HeapPage& page = pages_[tuple.page];
    if (tuple.slot >= page.tuples.size()) {
        return nullptr;
    }
    const std::optional<HeapTuple>& slot = page.tuples[tuple.slot];
    return slot.has_value() ? &slot.value() : nullptr;
}

HeapTuple& HeapTable::RequireTuple(TupleId tuple)
{
    HeapTuple* found = FindTuple(tuple);
    if (found == nullptr) {
        throw std::out_of_range("tuple does not exist");
    }
    return *found;
}

const HeapTuple& HeapTable::RequireTuple(TupleId tuple) const
{
    const HeapTuple* found = FindTuple(tuple);
    if (found == nullptr) {
        throw std::out_of_range("tuple does not exist");
    }
    return *found;
}

void HeapTable::MarkPageDirty(std::uint32_t page)
{
    vm_.Clear(page);
}

void HeapTable::ClearXmax(HeapTupleHeader& header)
{
    if (header.HasFlag(HEAP_XMAX_IS_MULTI) && header.xmax != kInvalidXid) {
        (void)multixacts_.Remove(header.xmax);
    }
    header.xmax = kInvalidXid;
    header.xmax_action = XmaxAction::None;
    header.xmax_lock_mode = LockMode::ForShare;
    header.infomask &= ~(
        HEAP_XMAX_IS_MULTI |
        HEAP_XMAX_LOCK_ONLY |
        HEAP_XMAX_COMMITTED |
        HEAP_UPDATED);
    header.SetFlag(HEAP_XMAX_INVALID);
}

void HeapTable::SetSingleLock(HeapTupleHeader& header, Xid xid, LockMode mode)
{
    ClearXmax(header);
    header.xmax = xid;
    header.xmax_action = XmaxAction::Lock;
    header.xmax_lock_mode = mode;
    header.SetFlag(HEAP_XMAX_LOCK_ONLY);
    header.ClearFlag(HEAP_XMAX_INVALID);
}

void HeapTable::SetSingleWrite(
    HeapTupleHeader& header,
    Xid xid,
    XmaxAction action)
{
    ClearXmax(header);
    header.xmax = xid;
    header.xmax_action = action;
    header.ClearFlag(HEAP_XMAX_INVALID);
    if (action == XmaxAction::Update) {
        header.SetFlag(HEAP_UPDATED);
    }
}

void HeapTable::SetMultiXmax(
    HeapTupleHeader& header,
    const std::vector<MultiXactMember>& members,
    XmaxAction action)
{
    if (members.empty()) {
        ClearXmax(header);
        return;
    }

    const MultiXactId new_id = multixacts_.Allocate(members);
    if (header.HasFlag(HEAP_XMAX_IS_MULTI) && header.xmax != kInvalidXid) {
        (void)multixacts_.Remove(header.xmax);
    }

    const bool updated = header.HasFlag(HEAP_UPDATED) || action == XmaxAction::Update;
    header.xmax = new_id;
    header.xmax_action = XmaxAction::Multi;
    header.xmax_lock_mode = LockMode::ForShare;
    header.infomask &= ~(
        HEAP_XMAX_LOCK_ONLY |
        HEAP_XMAX_COMMITTED |
        HEAP_XMAX_INVALID |
        HEAP_UPDATED);
    header.SetFlag(HEAP_XMAX_IS_MULTI);
    if (AllLockMembers(members)) {
        header.SetFlag(HEAP_XMAX_LOCK_ONLY);
    }
    if (updated) {
        header.SetFlag(HEAP_UPDATED);
    }
}

void HeapTable::AssignXmaxMembers(
    HeapTupleHeader& header,
    const std::vector<MultiXactMember>& input_members,
    XmaxAction action)
{
    std::vector<MultiXactMember> members = input_members;
    NormalizeMultiXactMembers(members);

    if (members.empty()) {
        ClearXmax(header);
        return;
    }
    if (members.size() == 1U) {
        const MultiXactMember& only = members.front();
        if (IsLockOnlyMode(only.mode)) {
            SetSingleLock(header, only.xid, only.mode);
        } else {
            SetSingleWrite(header, only.xid, action);
        }
        return;
    }

    SetMultiXmax(header, members, action);
}

std::vector<MultiXactMember> HeapTable::CurrentMembers(
    const HeapTupleHeader& header) const
{
    if (header.xmax == kInvalidXid || header.xmax_action == XmaxAction::None) {
        return {};
    }
    if (header.HasFlag(HEAP_XMAX_IS_MULTI)) {
        return multixacts_.Get(header.xmax).members;
    }
    if (header.xmax_action == XmaxAction::Lock) {
        return {MultiXactMember{header.xmax, header.xmax_lock_mode}};
    }
    return {MultiXactMember{header.xmax, LockMode::Delete}};
}

XmaxResolution HeapTable::ResolveXmaxHeader(
    const HeapTupleHeader& header) const
{
    XmaxResolution resolution;
    resolution.present = header.xmax != kInvalidXid &&
        header.xmax_action != XmaxAction::None;
    resolution.raw_xmax = header.xmax;
    resolution.action = header.xmax_action;
    resolution.is_multi = header.HasFlag(HEAP_XMAX_IS_MULTI);
    resolution.updated = header.HasFlag(HEAP_UPDATED);
    resolution.multi_xact_id = resolution.is_multi
        ? header.xmax
        : kInvalidMultiXactId;

    if (!resolution.present) {
        return resolution;
    }

    const std::vector<MultiXactMember> members = CurrentMembers(header);
    resolution.members.reserve(members.size());
    for (const MultiXactMember& member : members) {
        const bool is_deleter = IsDeleterMode(member.mode);
        const TransactionStatus status = clog_.GetStatus(member.xid);
        resolution.members.push_back(ResolvedXmaxMember{
            member.xid,
            member.mode,
            status,
            !is_deleter,
            is_deleter});
        if (is_deleter) {
            if (!resolution.deleter.has_value()) {
                resolution.deleter = member.xid;
            }
        } else {
            resolution.lockers.push_back(member.xid);
        }
    }
    return resolution;
}

void HeapTable::CleanCompletedLocks(HeapTupleHeader& header)
{
    if (header.xmax == kInvalidXid || header.xmax_action == XmaxAction::None) {
        return;
    }

    if (!header.HasFlag(HEAP_XMAX_IS_MULTI)) {
        const TransactionStatus status = clog_.GetStatus(header.xmax);
        if (header.xmax_action == XmaxAction::Lock && IsFinishedStatus(status)) {
            ClearXmax(header);
        } else if (
            (header.xmax_action == XmaxAction::Delete ||
             header.xmax_action == XmaxAction::Update) &&
            status == TransactionStatus::Aborted) {
            ClearXmax(header);
        }
        return;
    }

    const std::vector<MultiXactMember> before = multixacts_.Get(header.xmax).members;
    std::vector<MultiXactMember> kept;
    kept.reserve(before.size());
    for (const MultiXactMember& member : before) {
        const TransactionStatus status = clog_.GetStatus(member.xid);
        if (status == TransactionStatus::Aborted) {
            continue;
        }
        if (IsLockOnlyMode(member.mode) && IsFinishedStatus(status)) {
            continue;
        }
        kept.push_back(member);
    }

    if (kept.size() == before.size()) {
        return;
    }

    const XmaxAction action = HasDeleterMember(kept)
        ? (header.HasFlag(HEAP_UPDATED) ? XmaxAction::Update : XmaxAction::Delete)
        : XmaxAction::Lock;
    AssignXmaxMembers(header, kept, action);
}

TupleId HeapTable::InsertUnlocked(Xid xmin, std::string data)
{
    if (pages_.empty() ||
        pages_.back().tuples.size() >= static_cast<std::size_t>(page_capacity_)) {
        HeapPage page;
        page.page_id = static_cast<std::uint32_t>(pages_.size());
        page.tuples.reserve(static_cast<std::size_t>(page_capacity_));
        pages_.push_back(std::move(page));
    }

    HeapPage& page = pages_.back();
    const std::uint32_t slot = static_cast<std::uint32_t>(page.tuples.size());

    HeapTuple tuple;
    tuple.tuple_id = next_tuple_id_;
    ++next_tuple_id_;
    tuple.header.xmin = xmin;
    tuple.header.infomask = HEAP_XMAX_INVALID;
    tuple.data = std::move(data);

    const TupleId id{page.page_id, slot};
    page.tuples.emplace_back(std::move(tuple));
    MarkPageDirty(page.page_id);
    return id;
}

TupleId HeapTable::Insert(Xid xmin, std::string data)
{
    std::lock_guard<std::mutex> guard(mutex_);
    return InsertUnlocked(xmin, std::move(data));
}

TupleId HeapTable::Update(
    Xid updater,
    TupleId old_tuple,
    std::string new_data,
    WriteResult* result)
{
    std::lock_guard<std::mutex> guard(mutex_);

    HeapTuple& tuple = RequireTuple(old_tuple);
    HeapTupleHeader& header = tuple.header;
    CleanCompletedLocks(header);

    const XmaxResolution resolution = ResolveXmaxHeader(header);

    if (resolution.deleter.has_value()) {
        const Xid existing = *resolution.deleter;
        if (existing == updater) {
            if (result != nullptr) {
                result->applied = false;
                result->already_applied = true;
            }
            return old_tuple;
        }
        const TransactionStatus status = clog_.GetStatus(existing);
        if (IsMaybeRunningStatus(status) || IsCommittedStatus(status)) {
            if (result != nullptr) {
                result->applied = false;
                result->already_applied = IsCommittedStatus(status);
                result->blocking_xids.push_back(existing);
            }
            return old_tuple;
        }
    }

    std::vector<MultiXactMember> members = CurrentMembers(header);
    members.push_back(MultiXactMember{updater, LockMode::Delete});
    NormalizeMultiXactMembers(members);
    header.SetFlag(HEAP_UPDATED);
    AssignXmaxMembers(header, members, XmaxAction::Update);
    MarkPageDirty(old_tuple.page);

    const TupleId new_tuple = InsertUnlocked(updater, std::move(new_data));
    if (result != nullptr) {
        result->applied = true;
        result->already_applied = false;
        result->blocking_xids.clear();
    }
    return new_tuple;
}

WriteResult HeapTable::Delete(Xid deleter, TupleId tuple_id)
{
    std::lock_guard<std::mutex> guard(mutex_);

    WriteResult result;
    HeapTuple& tuple = RequireTuple(tuple_id);
    HeapTupleHeader& header = tuple.header;
    CleanCompletedLocks(header);

    const XmaxResolution resolution = ResolveXmaxHeader(header);

    if (resolution.deleter.has_value()) {
        const Xid existing = *resolution.deleter;
        if (existing == deleter) {
            result.already_applied = true;
            return result;
        }
        const TransactionStatus status = clog_.GetStatus(existing);
        result.blocking_xids.push_back(existing);
        result.already_applied = IsCommittedStatus(status);
        return result;
    }

    std::vector<MultiXactMember> members = CurrentMembers(header);
    members.push_back(MultiXactMember{deleter, LockMode::Delete});
    NormalizeMultiXactMembers(members);
    header.ClearFlag(HEAP_UPDATED);
    AssignXmaxMembers(header, members, XmaxAction::Delete);
    MarkPageDirty(tuple_id.page);

    result.applied = true;
    return result;
}

LockResult HeapTable::Lock(Xid locker, TupleId tuple_id, LockMode mode)
{
    if (IsDeleterMode(mode)) {
        throw std::invalid_argument("Delete is not an explicit row-lock mode");
    }

    std::lock_guard<std::mutex> guard(mutex_);

    LockResult result;
    HeapTuple& tuple = RequireTuple(tuple_id);
    HeapTupleHeader& header = tuple.header;
    CleanCompletedLocks(header);

    if (header.xmax != kInvalidXid &&
        !header.HasFlag(HEAP_XMAX_IS_MULTI) &&
        (header.xmax_action == XmaxAction::Delete ||
         header.xmax_action == XmaxAction::Update)) {
        const TransactionStatus status = clog_.GetStatus(header.xmax);
        if (header.xmax == locker) {
            result.outcome = LockOutcome::AlreadyHeld;
            return result;
        }
        if (IsMaybeRunningStatus(status) || IsCommittedStatus(status)) {
            result.outcome = LockOutcome::Blocked;
            result.blocking_xids.push_back(header.xmax);
            return result;
        }
    }

    std::vector<MultiXactMember> members = CurrentMembers(header);
    if (HasDeleterMember(members)) {
        Xid existing_deleter = kInvalidXid;
        for (const MultiXactMember& member : members) {
            if (IsDeleterMode(member.mode)) {
                existing_deleter = member.xid;
                break;
            }
        }
        if (existing_deleter == locker) {
            result.outcome = LockOutcome::AlreadyHeld;
            return result;
        }
        result.outcome = LockOutcome::Blocked;
        if (existing_deleter != kInvalidXid) {
            result.blocking_xids.push_back(existing_deleter);
        }
        return result;
    }

    std::optional<LockMode> own_mode;
    for (const MultiXactMember& member : members) {
        if (member.xid != locker) {
            const TransactionStatus status = clog_.GetStatus(member.xid);
            if (IsMaybeRunningStatus(status) && LockModesConflict(mode, member.mode)) {
                result.blocking_xids.push_back(member.xid);
            }
        } else {
            own_mode = member.mode;
        }
    }

    if (!result.blocking_xids.empty()) {
        result.outcome = LockOutcome::Blocked;
        return result;
    }

    if (own_mode.has_value() &&
        StrongestLockMode(*own_mode, mode) == *own_mode &&
        *own_mode != LockMode::ForUpdate) {
        result.outcome = LockOutcome::AlreadyHeld;
        return result;
    }

    members.push_back(MultiXactMember{locker, mode});
    NormalizeMultiXactMembers(members);
    AssignXmaxMembers(header, members, XmaxAction::Lock);

    result.outcome = own_mode.has_value()
        ? LockOutcome::AlreadyHeld
        : LockOutcome::Acquired;
    return result;
}

LockResult HeapTable::LockForUpdate(Xid locker, TupleId tuple)
{
    return Lock(locker, tuple, LockMode::ForUpdate);
}

LockResult HeapTable::LockForKeyShare(Xid locker, TupleId tuple)
{
    return Lock(locker, tuple, LockMode::ForKeyShare);
}

LockResult HeapTable::LockForShare(Xid locker, TupleId tuple)
{
    return Lock(locker, tuple, LockMode::ForShare);
}

LockResult HeapTable::LockForNoKeyUpdate(Xid locker, TupleId tuple)
{
    return Lock(locker, tuple, LockMode::ForNoKeyUpdate);
}

std::optional<HeapTuple> HeapTable::GetTuple(TupleId tuple) const
{
    std::lock_guard<std::mutex> guard(mutex_);
    const HeapTuple* found = FindTuple(tuple);
    if (found == nullptr) {
        return std::nullopt;
    }
    return *found;
}

HeapTupleHeader HeapTable::GetHeader(TupleId tuple) const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return RequireTuple(tuple).header;
}

XmaxResolution HeapTable::ResolveXmax(TupleId tuple_id) const
{
    std::lock_guard<std::mutex> guard(mutex_);
    const HeapTuple& tuple = RequireTuple(tuple_id);
    return ResolveXmaxHeader(tuple.header);
}

bool HeapTable::IsVisible(
    TupleId tuple_id,
    Xid self,
    const Snapshot& snapshot) const
{
    std::lock_guard<std::mutex> guard(mutex_);
    const HeapTuple& tuple = RequireTuple(tuple_id);
    const HeapTupleHeader& header = tuple.header;

    if (header.xmin == kInvalidXid) {
        return false;
    }

    if (header.xmin != self &&
        header.xmin != kFrozenXid &&
        header.xmin != kBootstrapXid &&
        !snapshot.IsVisible(header.xmin, clog_, self)) {
        return false;
    }

    const XmaxResolution resolution = ResolveXmaxHeader(header);
    if (!resolution.deleter.has_value()) {
        return true;
    }

    const Xid deleter = *resolution.deleter;
    if (deleter == self) {
        return false;
    }
    const TransactionStatus status = clog_.GetStatus(deleter);
    if (!IsCommittedStatus(status)) {
        return true;
    }
    return !snapshot.IsVisible(deleter, clog_, self);
}

VacuumStats HeapTable::Vacuum(const VacuumOptions& options)
{
    std::lock_guard<std::mutex> guard(mutex_);

    VacuumStats stats;
    stats.new_relfrozenxid = relfrozenxid_;
    std::optional<Xid> min_unfrozen;
    bool skipped_visible_data = false;

    for (std::size_t page_index = 0; page_index < pages_.size(); ++page_index) {
        const std::uint32_t page_id = static_cast<std::uint32_t>(page_index);

        if (options.freeze && vm_.IsAllFrozen(page_id)) {
            ++stats.pages_skipped_frozen;
            continue;
        }
        if (!options.freeze && vm_.IsAllVisible(page_id)) {
            ++stats.pages_skipped_visible;
            skipped_visible_data = true;
            continue;
        }

        ++stats.pages_scanned;
        HeapPage& page = pages_[page_index];
        bool page_has_live = false;
        bool page_all_visible = true;
        bool page_all_frozen = true;

        for (std::optional<HeapTuple>& slot : page.tuples) {
            if (!slot.has_value()) {
                continue;
            }

            ++stats.tuples_examined;
            HeapTupleHeader& header = slot->header;
            bool tuple_live = true;

            TransactionStatus xmin_status = TransactionStatus::Unknown;
            if (header.xmin == kInvalidXid) {
                tuple_live = false;
            } else if (header.xmin == kFrozenXid) {
                xmin_status = TransactionStatus::Frozen;
            } else if (header.xmin == kBootstrapXid) {
                xmin_status = TransactionStatus::Committed;
            } else {
                xmin_status = clog_.GetStatus(header.xmin);
                if (xmin_status == TransactionStatus::Aborted) {
                    tuple_live = false;
                }
            }

            std::vector<MultiXactMember> members = CurrentMembers(header);
            const std::vector<MultiXactMember> before = members;
            std::vector<MultiXactMember> kept;
            kept.reserve(members.size());
            for (const MultiXactMember& member : members) {
                const TransactionStatus status = clog_.GetStatus(member.xid);
                if (status == TransactionStatus::Aborted) {
                    ++stats.multixact_members_removed;
                    continue;
                }
                if (IsLockOnlyMode(member.mode) && IsFinishedStatus(status)) {
                    ++stats.multixact_members_removed;
                    continue;
                }
                kept.push_back(member);
            }

            if (!HasSameMember(before, kept)) {
                ++stats.multixacts_cleaned;
                const XmaxAction action = HasDeleterMember(kept)
                    ? (header.HasFlag(HEAP_UPDATED)
                           ? XmaxAction::Update
                           : XmaxAction::Delete)
                    : XmaxAction::Lock;
                AssignXmaxMembers(header, kept, action);
            }

            bool has_active_member = false;
            bool has_deleter = false;
            bool deleter_old_enough = false;
            bool deleter_committed = false;
            for (const MultiXactMember& member : kept) {
                const TransactionStatus status = clog_.GetStatus(member.xid);
                if (IsMaybeRunningStatus(status)) {
                    has_active_member = true;
                }
                if (IsDeleterMode(member.mode)) {
                    has_deleter = true;
                    if (IsCommittedStatus(status)) {
                        deleter_committed = true;
                        if (XidPrecedes(member.xid, options.oldest_xmin)) {
                            deleter_old_enough = true;
                        }
                    }
                }
            }

            if (tuple_live &&
                IsCommittedStatus(xmin_status) &&
                header.xmin != kFrozenXid &&
                header.xmin != kBootstrapXid &&
                XidPrecedes(header.xmin, options.freeze_limit)) {
                header.xmin = kFrozenXid;
                header.SetFlag(HEAP_XMIN_FROZEN);
                header.SetFlag(HEAP_XMIN_COMMITTED);
                ++stats.tuples_frozen;
            }

            if (tuple_live &&
                deleter_committed &&
                deleter_old_enough &&
                !has_active_member) {
                tuple_live = false;
            }

            if (!tuple_live) {
                if (header.HasFlag(HEAP_XMAX_IS_MULTI) &&
                    header.xmax != kInvalidXid) {
                    (void)multixacts_.Remove(header.xmax);
                }
                slot.reset();
                ++stats.tuples_removed;
                continue;
            }

            page_has_live = true;
            if (header.xmin != kFrozenXid &&
                header.xmin != kBootstrapXid &&
                IsNormalXid(header.xmin)) {
                if (!min_unfrozen.has_value() ||
                    XidPrecedes(header.xmin, *min_unfrozen)) {
                    min_unfrozen = header.xmin;
                }
            }

            if (header.xmin == kInvalidXid ||
                IsMaybeRunningStatus(xmin_status)) {
                page_all_visible = false;
            }
            if (has_deleter) {
                page_all_visible = false;
            }
            if (header.xmin != kFrozenXid) {
                page_all_frozen = false;
            }
        }

        if (!page_has_live || !page_all_visible) {
            vm_.Clear(page_id);
            continue;
        }

        if (page_all_frozen) {
            if (!vm_.IsAllFrozen(page_id)) {
                ++stats.pages_marked_all_frozen;
            }
            if (!vm_.IsAllVisible(page_id)) {
                ++stats.pages_marked_all_visible;
            }
            vm_.MarkAllFrozen(page_id);
        } else {
            const bool was_visible = vm_.IsAllVisible(page_id);
            vm_.Clear(page_id);
            vm_.MarkAllVisible(page_id);
            if (!was_visible) {
                ++stats.pages_marked_all_visible;
            }
        }
    }

    if (!skipped_visible_data && !min_unfrozen.has_value()) {
        relfrozenxid_ = NormalizeNormalXid(options.oldest_xmin);
    } else if (!skipped_visible_data && min_unfrozen.has_value()) {
        Xid candidate = *min_unfrozen;
        if (XidPrecedes(options.oldest_xmin, candidate)) {
            candidate = NormalizeNormalXid(options.oldest_xmin);
        }
        if (candidate == relfrozenxid_ || XidFollows(candidate, relfrozenxid_)) {
            relfrozenxid_ = candidate;
        }
    }
    stats.new_relfrozenxid = relfrozenxid_;
    return stats;
}

Xid HeapTable::RelFrozenXid() const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return relfrozenxid_;
}

void HeapTable::SetRelFrozenXid(Xid xid)
{
    std::lock_guard<std::mutex> guard(mutex_);
    relfrozenxid_ = NormalizeNormalXid(xid);
}

std::uint32_t HeapTable::PageCount() const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return static_cast<std::uint32_t>(pages_.size());
}

std::uint64_t HeapTable::LiveTupleCount() const
{
    std::lock_guard<std::mutex> guard(mutex_);
    std::uint64_t count = 0U;
    for (const HeapPage& page : pages_) {
        for (const std::optional<HeapTuple>& slot : page.tuples) {
            if (slot.has_value()) {
                ++count;
            }
        }
    }
    return count;
}

}  // namespace mvcc
