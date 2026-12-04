#include "xlog/ail.hpp"

#include <set>
#include <utility>

namespace xlog {

void ActiveItemList::insert(Lsn commit_lsn,
                            const std::vector<ObjectId>& objects) {
    // A checkpoint contributes one AIL entry per object. The same object may
    // legitimately appear at several LSNs (one per checkpoint); every entry is
    // retained so an older LSN is never replaced by a newer checkpoint.
    for (ObjectId object_id : objects) {
        by_lsn_[commit_lsn].insert(object_id);
        by_object_[object_id].insert(commit_lsn);
    }
}

Lsn ActiveItemList::removeOldest(ObjectId object_id) {
    const auto object_it = by_object_.find(object_id);
    if (object_it == by_object_.end() || object_it->second.empty()) {
        return kInvalidLsn;
    }

    const Lsn oldest = *object_it->second.begin();
    object_it->second.erase(object_it->second.begin());
    if (object_it->second.empty()) {
        by_object_.erase(object_it);
    }

    const auto lsn_it = by_lsn_.find(oldest);
    if (lsn_it != by_lsn_.end()) {
        lsn_it->second.erase(object_id);
        if (lsn_it->second.empty()) {
            by_lsn_.erase(lsn_it);
        }
    }
    return oldest;
}

ActiveItemList::Batch ActiveItemList::takeUpToLsn(Lsn target_lsn) {
    Batch batch;
    std::set<ObjectId> unique_objects;

    auto lsn_it = by_lsn_.begin();
    while (lsn_it != by_lsn_.end() && lsn_it->first <= target_lsn) {
        const Lsn lsn = lsn_it->first;
        for (ObjectId object_id : lsn_it->second) {
            unique_objects.insert(object_id);
            batch.entries.emplace_back(lsn, object_id);

            auto object_it = by_object_.find(object_id);
            if (object_it != by_object_.end()) {
                object_it->second.erase(lsn);
                if (object_it->second.empty()) {
                    by_object_.erase(object_it);
                }
            }
        }
        if (batch.max_lsn < lsn) {
            batch.max_lsn = lsn;
        }
        lsn_it = by_lsn_.erase(lsn_it);
    }

    batch.objects.assign(unique_objects.begin(), unique_objects.end());
    return batch;
}

void ActiveItemList::reinsert(
    const std::vector<std::pair<Lsn, ObjectId>>& entries) {
    for (const auto& entry : entries) {
        by_lsn_[entry.first].insert(entry.second);
        by_object_[entry.second].insert(entry.first);
    }
}

Lsn ActiveItemList::oldestLsn() const {
    if (by_lsn_.empty()) {
        return kInvalidLsn;
    }
    return by_lsn_.begin()->first;
}

Lsn ActiveItemList::oldestLsnFor(ObjectId object_id) const {
    const auto object_it = by_object_.find(object_id);
    if (object_it == by_object_.end() || object_it->second.empty()) {
        return kInvalidLsn;
    }
    return *object_it->second.begin();
}

bool ActiveItemList::oldestEntry(Lsn& lsn, ObjectId& object_id) const {
    if (by_lsn_.empty()) {
        return false;
    }
    const auto& front = *by_lsn_.begin();
    if (front.second.empty()) {
        return false;
    }
    lsn = front.first;
    object_id = *front.second.begin();
    return true;
}

bool ActiveItemList::contains(ObjectId object_id) const {
    return by_object_.find(object_id) != by_object_.end();
}

std::size_t ActiveItemList::size() const {
    std::size_t total = 0;
    for (const auto& entry : by_lsn_) {
        total += entry.second.size();
    }
    return total;
}

std::size_t ActiveItemList::objectCount() const {
    return by_object_.size();
}

bool ActiveItemList::empty() const {
    return by_lsn_.empty();
}

}  // namespace xlog
