#pragma once

#include "mvcc/xid.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

namespace mvcc {

enum class LockMode : std::uint8_t {
    ForKeyShare = 0,
    ForShare = 1,
    ForNoKeyUpdate = 2,
    ForUpdate = 3,
    Delete = 4,

    KeyShare = ForKeyShare,
    Share = ForShare,
    NoKeyUpdate = ForNoKeyUpdate,
    Update = ForUpdate,
};

inline constexpr bool IsDeleterMode(LockMode mode) noexcept
{
    return mode == LockMode::Delete;
}

inline constexpr bool IsLockOnlyMode(LockMode mode) noexcept
{
    return !IsDeleterMode(mode);
}

bool LockModesConflict(LockMode lhs, LockMode rhs) noexcept;
LockMode StrongestLockMode(LockMode lhs, LockMode rhs) noexcept;
const char* LockModeName(LockMode mode) noexcept;

struct MultiXactMember {
    Xid xid = kInvalidXid;
    LockMode mode = LockMode::ForShare;

    friend bool operator==(const MultiXactMember& lhs, const MultiXactMember& rhs) noexcept
    {
        return lhs.xid == rhs.xid && lhs.mode == rhs.mode;
    }
};

struct MultiXact {
    MultiXactId id = kInvalidMultiXactId;
    std::vector<MultiXactMember> members;
};

class MultiXactManager {
public:
    MultiXactId Allocate(std::vector<MultiXactMember> members);
    [[nodiscard]] MultiXact Get(MultiXactId id) const;
    [[nodiscard]] bool Contains(MultiXactId id) const;
    bool Remove(MultiXactId id);
    [[nodiscard]] std::size_t Count() const;
    [[nodiscard]] MultiXactId NextId() const;

private:
    mutable std::mutex mutex_;
    MultiXactId next_id_ = kFirstMultiXactId;
    std::map<MultiXactId, MultiXact> multixacts_;
};

void NormalizeMultiXactMembers(std::vector<MultiXactMember>& members);

}  // namespace mvcc
