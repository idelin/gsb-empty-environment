#include "bacnet/clause24/key_ring.hpp"

#include <ctime>
#include <utility>

namespace bacnet::clause24 {

std::uint32_t systemClockSeconds() {
    return static_cast<std::uint32_t>(std::time(nullptr));
}

KeyRing::KeyRing(ClockFn clock) : clock_(std::move(clock)) {
    if (!clock_) clock_ = systemClockSeconds;
}

std::uint32_t KeyRing::now() const { return clock_(); }

Status KeyRing::installInitial(std::uint8_t revision, std::vector<KeySet> keys) {
    if (hasCurrent_) return Error::KeyRevisionExists;
    if (keys.empty()) return Error::InvalidArgument;

    currentRevision_ = revision;
    currentKeys_.clear();
    for (KeySet& key : keys) {
        currentKeys_.emplace(key.keyIdentifier, std::move(key));
    }
    hasCurrent_ = true;
    return Status(Error::Ok);
}

Status KeyRing::installInitial(std::uint8_t revision, KeySet key) {
    std::vector<KeySet> keys;
    keys.push_back(std::move(key));
    return installInitial(revision, std::move(keys));
}

Status KeyRing::rotate(std::uint8_t newRevision, std::vector<KeySet> keys,
                      std::uint32_t graceSeconds) {
    if (!hasCurrent_) return Error::InvalidArgument;
    if (keys.empty()) return Error::InvalidArgument;
    if (newRevision == currentRevision_) return Error::KeyRevisionExists;
    if (newRevision < currentRevision_) return Error::KeyDowngrade;

    // The active generation becomes the only legacy generation.  Any older
    // legacy generation is evicted: the protocol transition supports exactly
    // two overlapping KeyRevisions.
    legacyRevision_ = currentRevision_;
    legacyKeys_ = std::move(currentKeys_);
    hasLegacy_ = true;
    legacyRevoked_ = false;
    graceUntil_ = now() + graceSeconds;

    currentRevision_ = newRevision;
    currentKeys_.clear();
    for (KeySet& key : keys) {
        currentKeys_.emplace(key.keyIdentifier, std::move(key));
    }
    return Status(Error::Ok);
}

Status KeyRing::rotate(std::uint8_t newRevision, KeySet key,
                       std::uint32_t graceSeconds) {
    std::vector<KeySet> keys;
    keys.push_back(std::move(key));
    return rotate(newRevision, std::move(keys), graceSeconds);
}

KeyLookup KeyRing::find(std::uint8_t revision, std::uint16_t keyIdentifier) {
    if (hasCurrent_ && revision == currentRevision_) {
        auto it = currentKeys_.find(keyIdentifier);
        if (it == currentKeys_.end()) return KeyLookup{KeyLookupStatus::NotFound, nullptr};
        return KeyLookup{KeyLookupStatus::FoundActive, &it->second};
    }

    if (hasLegacy_ && revision == legacyRevision_) {
        if (!legacyRevoked_ && now() >= graceUntil_) {
            // Latch permanently: a later clock change cannot revive the old key.
            legacyRevoked_ = true;
        }
        if (legacyRevoked_) {
            return KeyLookup{KeyLookupStatus::Revoked, nullptr};
        }
        auto it = legacyKeys_.find(keyIdentifier);
        if (it == legacyKeys_.end()) return KeyLookup{KeyLookupStatus::NotFound, nullptr};
        return KeyLookup{KeyLookupStatus::FoundLegacy, &it->second};
    }

    return KeyLookup{KeyLookupStatus::NotFound, nullptr};
}

void KeyRing::revokeLegacyNow() {
    if (hasLegacy_) legacyRevoked_ = true;
}

} // namespace bacnet::clause24
