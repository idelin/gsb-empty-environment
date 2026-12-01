#ifndef MPGRE_REPLAY_HPP
#define MPGRE_REPLAY_HPP

#include <cstdint>
#include <map>
#include <mutex>

namespace mpgre {

enum class ReplayDecision : std::uint8_t {
    Accepted,        // New sequence (advance, jump, or fresh in-window late packet)
    Duplicate,        // Sequence already seen inside the window
    OutsideWindow     // Sequence is too old / too far behind the high-water mark
};

// RFC 6479-style sliding anti-replay window for 32-bit GRE sequence numbers.
// The bitmap bit k records whether sequence (high - k) modulo 2^32 was seen.
// A window of at most 64 packets keeps the state to one 64-bit word.
class ReplayWindow {
public:
    explicit ReplayWindow(std::uint32_t windowSize = 64U);

    ReplayDecision accept(std::uint32_t sequence);
    void reset();

    bool initialized() const noexcept;
    std::uint32_t highSequence() const noexcept;
    std::uint32_t windowSize() const noexcept;

private:
    std::uint64_t bitmap_ = 0;
    std::uint32_t high_ = 0;
    std::uint32_t window_ = 64U;
    bool initialized_ = false;
};

// Identifies one GRE sequence space: the tunnel endpoints plus the Key that
// the authorization table binds to a VRF.
struct FlowKey {
    std::uint32_t outerSource = 0;
    std::uint32_t outerDestination = 0;
    std::uint32_t greKey = 0;

    bool operator<(const FlowKey& other) const {
        if (outerSource != other.outerSource) {
            return outerSource < other.outerSource;
        }
        if (outerDestination != other.outerDestination) {
            return outerDestination < other.outerDestination;
        }
        return greKey < other.greKey;
    }
};

// Per-flow replay windows. Thread-safe for concurrent Verifier calls.
class ReplayTracker {
public:
    explicit ReplayTracker(std::uint32_t windowSize = 64U);

    ReplayDecision checkAndCommit(const FlowKey& flow, std::uint32_t sequence);
    void reset();

private:
    std::mutex mutex_;
    std::uint32_t windowSize_;
    std::map<FlowKey, ReplayWindow> windows_;
};

} // namespace mpgre

#endif // MPGRE_REPLAY_HPP
