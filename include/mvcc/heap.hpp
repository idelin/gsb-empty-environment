#pragma once

#include "mvcc/clog.hpp"
#include "mvcc/multixact.hpp"
#include "mvcc/transaction.hpp"
#include "mvcc/visibility_map.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace mvcc {

inline constexpr std::uint32_t HEAP_XMAX_IS_MULTI = 0x0001U;
inline constexpr std::uint32_t HEAP_XMAX_LOCK_ONLY = 0x0002U;
inline constexpr std::uint32_t HEAP_XMIN_FROZEN = 0x0004U;
inline constexpr std::uint32_t HEAP_XMIN_COMMITTED = 0x0008U;
inline constexpr std::uint32_t HEAP_XMAX_COMMITTED = 0x0010U;
inline constexpr std::uint32_t HEAP_XMAX_INVALID = 0x0020U;
inline constexpr std::uint32_t HEAP_UPDATED = 0x0040U;

enum class XmaxAction : std::uint8_t {
    None = 0,
    Lock = 1,
    Delete = 2,
    Update = 3,
    Multi = 4,
};

struct HeapTupleHeader {
    Xid xmin = kInvalidXid;
    Xid xmax = kInvalidXid;
    XmaxAction xmax_action = XmaxAction::None;
    LockMode xmax_lock_mode = LockMode::ForShare;
    std::uint32_t infomask = HEAP_XMAX_INVALID;

    [[nodiscard]] bool HasFlag(std::uint32_t flag) const noexcept
    {
        return (infomask & flag) != 0U;
    }

    void SetFlag(std::uint32_t flag) noexcept
    {
        infomask |= flag;
    }

    void ClearFlag(std::uint32_t flag) noexcept
    {
        infomask &= ~flag;
    }
};

struct HeapTuple {
    std::uint64_t tuple_id = 0;
    HeapTupleHeader header;
    std::string data;
};

struct HeapPage {
    std::uint32_t page_id = 0;
    std::vector<std::optional<HeapTuple>> tuples;
};

struct TupleId {
    std::uint32_t page = 0;
    std::uint32_t slot = 0;

    friend constexpr bool operator==(TupleId lhs, TupleId rhs) noexcept
    {
        return lhs.page == rhs.page && lhs.slot == rhs.slot;
    }

    friend constexpr bool operator!=(TupleId lhs, TupleId rhs) noexcept
    {
        return !(lhs == rhs);
    }
};

struct ResolvedXmaxMember {
    Xid xid = kInvalidXid;
    LockMode mode = LockMode::ForShare;
    TransactionStatus status = TransactionStatus::Unknown;
    bool lock_only = true;
    bool deleter = false;
};

struct XmaxResolution {
    bool present = false;
    bool is_multi = false;
    MultiXactId multi_xact_id = kInvalidMultiXactId;
    Xid raw_xmax = kInvalidXid;
    XmaxAction action = XmaxAction::None;
    std::vector<ResolvedXmaxMember> members;
    std::vector<Xid> lockers;
    std::optional<Xid> deleter;
    bool updated = false;
};

enum class LockOutcome : std::uint8_t {
    Acquired = 0,
    AlreadyHeld = 1,
    Blocked = 2,
};

struct LockResult {
    LockOutcome outcome = LockOutcome::Blocked;
    std::vector<Xid> blocking_xids;

    [[nodiscard]] bool Acquired() const noexcept
    {
        return outcome != LockOutcome::Blocked;
    }
};

struct WriteResult {
    bool applied = false;
    bool already_applied = false;
    std::vector<Xid> blocking_xids;
};

struct VacuumOptions {
    Xid oldest_xmin = kFirstNormalXid;
    Xid freeze_limit = kFirstNormalXid;
    Xid next_xid = kFirstNormalXid;
    bool freeze = false;
};

struct VacuumStats {
    std::uint64_t pages_scanned = 0;
    std::uint64_t pages_skipped_visible = 0;
    std::uint64_t pages_skipped_frozen = 0;
    std::uint64_t tuples_examined = 0;
    std::uint64_t tuples_removed = 0;
    std::uint64_t tuples_frozen = 0;
    std::uint64_t multixact_members_removed = 0;
    std::uint64_t multixacts_cleaned = 0;
    std::uint64_t pages_marked_all_visible = 0;
    std::uint64_t pages_marked_all_frozen = 0;
    Xid new_relfrozenxid = kFirstNormalXid;
};

class HeapTable {
public:
    HeapTable(
        const Clog& clog,
        MultiXactManager& multixacts,
        std::uint32_t page_capacity = 64U,
        Xid relfrozenxid = kFirstNormalXid);

    TupleId Insert(Xid xmin, std::string data);
    TupleId Update(
        Xid updater,
        TupleId old_tuple,
        std::string new_data,
        WriteResult* result = nullptr);
    WriteResult Delete(Xid deleter, TupleId tuple);

    LockResult Lock(Xid locker, TupleId tuple, LockMode mode);
    LockResult LockForUpdate(Xid locker, TupleId tuple);
    LockResult LockForKeyShare(Xid locker, TupleId tuple);
    LockResult LockForShare(Xid locker, TupleId tuple);
    LockResult LockForNoKeyUpdate(Xid locker, TupleId tuple);

    [[nodiscard]] std::optional<HeapTuple> GetTuple(TupleId tuple) const;
    [[nodiscard]] HeapTupleHeader GetHeader(TupleId tuple) const;
    [[nodiscard]] XmaxResolution ResolveXmax(TupleId tuple) const;
    [[nodiscard]] bool IsVisible(
        TupleId tuple,
        Xid self,
        const Snapshot& snapshot) const;

    VacuumStats Vacuum(const VacuumOptions& options);

    [[nodiscard]] Xid RelFrozenXid() const;
    void SetRelFrozenXid(Xid xid);
    [[nodiscard]] std::uint32_t PageCount() const;
    [[nodiscard]] std::uint64_t LiveTupleCount() const;
    [[nodiscard]] const VisibilityMap& VM() const noexcept { return vm_; }
    [[nodiscard]] VisibilityMap& VM() noexcept { return vm_; }

private:
    HeapTuple* FindTuple(TupleId tuple);
    const HeapTuple* FindTuple(TupleId tuple) const;
    HeapTuple& RequireTuple(TupleId tuple);
    const HeapTuple& RequireTuple(TupleId tuple) const;

    void ClearXmax(HeapTupleHeader& header);
    void SetSingleLock(HeapTupleHeader& header, Xid xid, LockMode mode);
    void SetSingleWrite(HeapTupleHeader& header, Xid xid, XmaxAction action);
    void SetMultiXmax(
        HeapTupleHeader& header,
        const std::vector<MultiXactMember>& members,
        XmaxAction action);
    void AssignXmaxMembers(
        HeapTupleHeader& header,
        const std::vector<MultiXactMember>& members,
        XmaxAction action);
    void CleanCompletedLocks(HeapTupleHeader& header);
    void MarkPageDirty(std::uint32_t page);
    [[nodiscard]] std::vector<MultiXactMember> CurrentMembers(
        const HeapTupleHeader& header) const;
    [[nodiscard]] XmaxResolution ResolveXmaxHeader(
        const HeapTupleHeader& header) const;
    TupleId InsertUnlocked(Xid xmin, std::string data);

    const Clog& clog_;
    MultiXactManager& multixacts_;
    std::uint32_t page_capacity_;
    Xid relfrozenxid_;
    std::uint64_t next_tuple_id_ = 1U;
    std::vector<HeapPage> pages_;
    VisibilityMap vm_;
    mutable std::mutex mutex_;
};

}  // namespace mvcc
