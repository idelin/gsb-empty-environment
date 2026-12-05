#include "mioty/reassembly.hpp"

#include <cstring>

namespace mioty {

bool ReassemblyEngine::GroupKey::operator<(const GroupKey& other) const {
    const int euiCompare = std::memcmp(eui.data(), other.eui.data(), EUI64_SIZE);
    if (euiCompare != 0) return euiCompare < 0;
    return telegramId < other.telegramId;
}

ReassemblyEngine::ReassemblyEngine(std::int64_t timeoutMs) : timeoutMs_(timeoutMs) {}

ReasmResult ReassemblyEngine::completeGroup(const GroupKey& key, Group& group) {
    ReassembledMessage message;
    message.eui = key.eui;
    message.telegramId = group.telegramId;
    message.fragmentCount = group.total;
    message.data.reserve(512);
    for (std::uint8_t index = 0; index < group.total; ++index) {
        message.data.insert(message.data.end(), group.parts[index].begin(),
                            group.parts[index].end());
    }
    group.completed = true;
    ReasmResult result;
    result.status = ReasmStatus::Complete;
    result.message = std::move(message);
    return result;
}

ReasmResult ReassemblyEngine::addFragment(const Eui64& eui, const Fragment& fragment,
                                         std::int64_t nowMs) {
    if (!fragmentIsValid(fragment)) {
        return ReasmResult{ReasmStatus::OutOfRange, std::nullopt};
    }

    GroupKey key{eui, fragment.telegramId};
    auto it = groups_.find(key);

    if (it != groups_.end()) {
        Group& group = it->second;

        if (nowMs >= group.deadlineMs) {
            // Timeout boundary: discard the half-assembled group so old bytes
            // can never be stitched to post-timeout fragments.
            groups_.erase(it);
            auto fresh = groups_.emplace(key, Group{});
            Group& newGroup = fresh.first->second;
            newGroup.telegramId = fragment.telegramId;
            newGroup.total = fragment.total;
            newGroup.parts.assign(fragment.total, Bytes{});
            newGroup.parts[fragment.index] = fragment.data;
            newGroup.receivedMask = std::uint64_t{1} << fragment.index;
            newGroup.receivedCount = 1;
            newGroup.deadlineMs = nowMs + timeoutMs_;
            if (fragment.total == 1) {
                return completeGroup(key, newGroup);
            }
            return ReasmResult{ReasmStatus::ExpiredRestarted, std::nullopt};
        }

        if (group.completed) {
            if (fragment.total != group.total) {
                groups_.erase(it);
                auto fresh = groups_.emplace(key, Group{});
                Group& newGroup = fresh.first->second;
                newGroup.telegramId = fragment.telegramId;
                newGroup.total = fragment.total;
                newGroup.parts.assign(fragment.total, Bytes{});
                newGroup.parts[fragment.index] = fragment.data;
                newGroup.receivedMask = std::uint64_t{1} << fragment.index;
                newGroup.receivedCount = 1;
                newGroup.deadlineMs = nowMs + timeoutMs_;
                if (fragment.total == 1) return completeGroup(key, newGroup);
                return ReasmResult{ReasmStatus::Accepted, std::nullopt};
            }
            if ((group.receivedMask & (std::uint64_t{1} << fragment.index)) != 0) {
                if (group.parts[fragment.index] == fragment.data) {
                    return ReasmResult{ReasmStatus::Duplicate, std::nullopt};
                }
                return ReasmResult{ReasmStatus::DuplicateConflict, std::nullopt};
            }
        }

        const std::uint64_t bit = std::uint64_t{1} << fragment.index;
        if ((group.receivedMask & bit) != 0) {
            if (group.parts[fragment.index] == fragment.data) {
                return ReasmResult{ReasmStatus::Duplicate, std::nullopt};
            }
            return ReasmResult{ReasmStatus::DuplicateConflict, std::nullopt};
        }

        group.parts[fragment.index] = fragment.data;
        group.receivedMask |= bit;
        ++group.receivedCount;

        if (group.receivedCount == group.total) {
            group.deadlineMs = nowMs + timeoutMs_; // keep completed group for dedup
            return completeGroup(key, group);
        }
        return ReasmResult{ReasmStatus::Accepted, std::nullopt};
    }

    Group group;
    group.telegramId = fragment.telegramId;
    group.total = fragment.total;
    group.parts.assign(fragment.total, Bytes{});
    group.parts[fragment.index] = fragment.data;
    group.receivedMask = std::uint64_t{1} << fragment.index;
    group.receivedCount = 1;
    group.deadlineMs = nowMs + timeoutMs_;

    auto inserted = groups_.emplace(key, std::move(group));
    Group& stored = inserted.first->second;

    if (fragment.total == 1) {
        stored.deadlineMs = nowMs + timeoutMs_;
        return completeGroup(key, stored);
    }
    return ReasmResult{ReasmStatus::Accepted, std::nullopt};
}

std::size_t ReassemblyEngine::purgeExpired(std::int64_t nowMs) {
    std::size_t removed = 0;
    for (auto it = groups_.begin(); it != groups_.end();) {
        if (nowMs >= it->second.deadlineMs) {
            it = groups_.erase(it);
            ++removed;
        } else {
            ++it;
        }
    }
    return removed;
}

void ReassemblyEngine::clearEui(const Eui64& eui) {
    for (auto it = groups_.begin(); it != groups_.end();) {
        if (it->first.eui == eui) {
            it = groups_.erase(it);
        } else {
            ++it;
        }
    }
}

void ReassemblyEngine::clear() {
    groups_.clear();
}

std::size_t ReassemblyEngine::groupCount() const {
    return groups_.size();
}

std::size_t ReassemblyEngine::pendingFragmentCount(const Eui64& eui,
                                                  std::uint16_t telegramId) const {
    auto it = groups_.find(GroupKey{eui, telegramId});
    if (it == groups_.end()) return 0;
    return it->second.receivedCount;
}

} // namespace mioty
