#pragma once

#include <cstdint>
#include <map>

#include "bacnet/clause24/result.hpp"

namespace bacnet::clause24 {

// Identity of a replay domain: the pair named by the wire format,
// (SourceDeviceInstance, KeyRevision).  The bitmap is deliberately not keyed
// by KeyIdentifier so a key-id change inside the same revision does not reset
// the anti-replay state.
struct ReplayKey {
    std::uint32_t sourceDeviceInstance = 0;
    std::uint8_t keyRevision = 0;

    bool operator<(const ReplayKey& other) const {
        if (sourceDeviceInstance != other.sourceDeviceInstance) {
            return sourceDeviceInstance < other.sourceDeviceInstance;
        }
        return keyRevision < other.keyRevision;
    }
};

// Per-domain 64-position sliding bitmap over uint32 MessageIDs.
//
// Invariant: MessageID 0 is illegal; the window covers [top-63, top]; bit i of
// the bitmap records acceptance of (top - i).  A sequence at 0xFFFFFFFF
// latches exhaustion: later wrapped low ids are rejected explicitly instead
// of being silently re-accepted.
class ReplayWindow {
public:
    ReplayWindow() = default;
    explicit ReplayWindow(unsigned windowBits);

    // Checks `messageId` and, on Error::Ok, records it in the window.  Any
    // rejection leaves the state unchanged.
    Error check(std::uint32_t messageId);
    void reset();

    std::uint32_t top() const { return top_; }
    std::uint64_t bitmap() const { return bitmap_; }
    bool exhausted() const { return exhausted_; }
    unsigned windowBits() const { return windowBits_; }
    bool hasSeen() const { return top_ != 0; }

private:
    unsigned windowBits_ = 64;
    std::uint32_t top_ = 0; // 0 means "no sequence accepted yet" (ids start at 1)
    std::uint64_t bitmap_ = 0;
    bool exhausted_ = false;
};

// Map of replay windows keyed by (source device instance, key revision).
class ReplayCache {
public:
    Error check(const ReplayKey& key, std::uint32_t messageId);
    ReplayWindow* window(const ReplayKey& key);
    std::size_t size() const { return windows_.size(); }
    void clear() { windows_.clear(); }

private:
    std::map<ReplayKey, ReplayWindow> windows_;
};

// Send-side monotonic MessageID allocator.  Refuses to wrap past 0xFFFFFFFF;
// callers must rotate the KeyRevision (which opens a fresh replay domain)
// before exhaustion.  `seed()` restores a persisted high-water mark or sets
// the starting value for deterministic tests.
class MessageIdAllocator {
public:
    Result<std::uint32_t> allocate(const ReplayKey& key);
    void seed(const ReplayKey& key, std::uint32_t nextMessageId);
    void reset(const ReplayKey& key);
    std::uint32_t nextValue(const ReplayKey& key) const;

private:
    std::map<ReplayKey, std::uint32_t> next_;
};

} // namespace bacnet::clause24
