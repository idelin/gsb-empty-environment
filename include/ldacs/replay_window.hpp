#pragma once

#include <cstdint>
#include <map>

#include "ldacs/common.hpp"
#include "ldacs/frame.hpp"

namespace ldacs {

enum class ReplayDecision {
    Fresh,    // counter accepted and recorded
    Duplicate, // exact counter already seen inside the window
    TooOld    // counter lies below the sliding window floor (rollback)
};

// Bitmap sliding window over a monotonic 40-bit frame sequence
// (superframe << 16 | multiframe). The window covers `widthBits` recent
// sequence numbers; duplicates and rollback counters are rejected.
class SlidingWindow {
public:
    explicit SlidingWindow(uint64_t widthBits = 64);

    ReplayDecision check(uint64_t sequence);

    uint64_t highest() const { return highest_; }
    uint64_t accepted() const { return accepted_; }
    bool initialized() const { return initialized_; }
    void reset();

private:
    uint64_t widthBits_;
    uint64_t highest_ = 0;
    uint64_t bitmap_ = 0;
    uint64_t accepted_ = 0;
    bool initialized_ = false;
};

// Per-aircraft anti-replay guard. Each aircraft session owns windows keyed by
// the link context (GS-ID, channel, direction, channel class) because those
// contexts use distinct derived keys and independent counter spaces.
class AntiReplayTracker {
public:
    explicit AntiReplayTracker(uint64_t windowBits = 64);

    ReplayDecision checkAndRecord(uint32_t icao, uint16_t gsId, uint8_t channelId,
                                  Direction direction, ChannelClass channelClass,
                                  uint64_t sequence);

    size_t contextCount() const { return windows_.size(); }
    void reset();

private:
    struct ContextKey {
        uint32_t icao;
        uint16_t gsId;
        uint8_t channelId;
        uint8_t direction;
        uint8_t channelClass;

        bool operator<(const ContextKey& other) const {
            if (icao != other.icao) return icao < other.icao;
            if (gsId != other.gsId) return gsId < other.gsId;
            if (channelId != other.channelId) return channelId < other.channelId;
            if (direction != other.direction) return direction < other.direction;
            return channelClass < other.channelClass;
        }
    };

    uint64_t windowBits_;
    std::map<ContextKey, SlidingWindow> windows_;
};

} // namespace ldacs
