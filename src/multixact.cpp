#include "mvcc/multixact.hpp"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace mvcc {

namespace {

std::uint8_t LockModeStrength(LockMode mode) noexcept
{
    switch (mode) {
    case LockMode::ForKeyShare:
        return 0U;
    case LockMode::ForShare:
        return 1U;
    case LockMode::ForNoKeyUpdate:
        return 2U;
    case LockMode::ForUpdate:
        return 3U;
    case LockMode::Delete:
        return 4U;
    }
    return 0U;
}

MultiXactId NextMultiXactIdUnchecked(MultiXactId id) noexcept
{
    if (id == 0xFFFFFFFFU) {
        return kFirstMultiXactId;
    }
    return static_cast<MultiXactId>(id + 1U);
}

}  // namespace

bool LockModesConflict(LockMode lhs, LockMode rhs) noexcept
{
    if (lhs == LockMode::Delete || rhs == LockMode::Delete) {
        return true;
    }
    if (lhs == LockMode::ForUpdate || rhs == LockMode::ForUpdate) {
        return true;
    }
    if (lhs == LockMode::ForNoKeyUpdate || rhs == LockMode::ForNoKeyUpdate) {
        return !(lhs == LockMode::ForKeyShare || rhs == LockMode::ForKeyShare);
    }
    return false;
}

LockMode StrongestLockMode(LockMode lhs, LockMode rhs) noexcept
{
    return LockModeStrength(lhs) >= LockModeStrength(rhs) ? lhs : rhs;
}

const char* LockModeName(LockMode mode) noexcept
{
    switch (mode) {
    case LockMode::ForKeyShare:
        return "FOR KEY SHARE";
    case LockMode::ForShare:
        return "FOR SHARE";
    case LockMode::ForNoKeyUpdate:
        return "FOR NO KEY UPDATE";
    case LockMode::ForUpdate:
        return "FOR UPDATE";
    case LockMode::Delete:
        return "DELETE/UPDATE";
    }
    return "unknown";
}

void NormalizeMultiXactMembers(std::vector<MultiXactMember>& members)
{
    std::vector<MultiXactMember> normalized;
    normalized.reserve(members.size());

    for (const MultiXactMember& member : members) {
        if (member.xid == kInvalidXid) {
            continue;
        }

        const auto found = std::find_if(
            normalized.begin(),
            normalized.end(),
            [member](const MultiXactMember& existing) {
                return existing.xid == member.xid;
            });
        if (found == normalized.end()) {
            normalized.push_back(member);
        } else {
            found->mode = StrongestLockMode(found->mode, member.mode);
        }
    }

    members.swap(normalized);
}

MultiXactId MultiXactManager::Allocate(std::vector<MultiXactMember> members)
{
    NormalizeMultiXactMembers(members);
    if (members.empty()) {
        throw std::invalid_argument("cannot allocate an empty MultiXact");
    }

    std::lock_guard<std::mutex> guard(mutex_);

    MultiXactId id = next_id_ == kInvalidMultiXactId ? kFirstMultiXactId : next_id_;
    while (multixacts_.find(id) != multixacts_.end()) {
        id = NextMultiXactIdUnchecked(id);
    }

    MultiXact multixact;
    multixact.id = id;
    multixact.members = std::move(members);
    multixacts_.emplace(id, multixact);

    next_id_ = NextMultiXactIdUnchecked(id);
    return id;
}

MultiXact MultiXactManager::Get(MultiXactId id) const
{
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = multixacts_.find(id);
    if (found == multixacts_.end()) {
        throw std::out_of_range(
            "unknown MultiXactId " + std::to_string(id));
    }
    return found->second;
}

bool MultiXactManager::Contains(MultiXactId id) const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return multixacts_.find(id) != multixacts_.end();
}

bool MultiXactManager::Remove(MultiXactId id)
{
    std::lock_guard<std::mutex> guard(mutex_);
    return multixacts_.erase(id) != 0U;
}

std::size_t MultiXactManager::Count() const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return multixacts_.size();
}

MultiXactId MultiXactManager::NextId() const
{
    std::lock_guard<std::mutex> guard(mutex_);
    return next_id_;
}

}  // namespace mvcc
