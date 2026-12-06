#pragma once

#include "cvll.hpp"
#include "j_frame.hpp"
#include "replay_window.hpp"
#include "types.hpp"

#include <cstdint>
#include <vector>

namespace link16 {

// Result of an inbound frame processing attempt. `payload` and `jHeader` are
// populated only when `accepted` is true; on rejection they remain empty.
struct OpenResult {
    bool accepted = false;
    RejectReason reason = RejectReason::None;
    SlotCoordinate coordinate{};
    uint64_t linearSlot = 0;
    uint32_t transportPeriod = 0;
    uint32_t messagePeriod = 0;
    JSeriesHeader jHeader{};
    std::vector<uint8_t> payload;
};

// Observable counters. Rejected-frame counters are audit state and never touch
// the replay window or CVLL lifecycle.
struct EngineStats {
    uint64_t sealed = 0;
    uint64_t accepted = 0;
    uint64_t rejectedMalformed = 0;
    uint64_t rejectedDowngrade = 0;
    uint64_t rejectedSlot = 0;   // stale + replay
    uint64_t rejectedKeyPeriod = 0;
    uint64_t rejectedAuth = 0;  // transport + message MIC failures
    uint64_t rejectedJHeader = 0;
    uint64_t rejectedPolicy = 0; // flags/coordinate/length policy
};

// Link 16 security engine: dual-layer CVLL rotation, three-level slot sliding
// anti-replay window and constant-time J-header/payload integrity.
//
// Usage (sender):
//   Link16SecurityEngine engine(config, roots);
//   auto wire = engine.seal(jHeader, tacticalPayload, coordinate);
//
// Usage (receiver, called by the slot frame de-capsulation module):
//   engine.advanceClock(coordinate); // optional slot tick for CVLL lifecycle
//   OpenResult result = engine.open(wire);
//   if (result.accepted) { scheduler.dispatch(result); }
//
// The class is not thread-safe; a terminal protocol stack should call it from
// its single slot-processing task or serialize access externally.
class Link16SecurityEngine {
public:
    Link16SecurityEngine(const EngineConfig& config, const RootKeyMaterial& roots);

    const EngineConfig& config() const;
    CvllManager& keyManager();
    const CvllManager& keyManager() const;
    SlidingReplayWindow& replayWindow();
    const SlidingReplayWindow& replayWindow() const;
    const EngineStats& stats() const;

    // Slot tick from the timeslot frame module; drives CVLL lifecycle rotation.
    std::vector<CvllRotationEvent> advanceClock(const SlotCoordinate& coordinate);
    std::vector<CvllRotationEvent> advanceClockLinear(uint64_t linearSlot);

    // Protect a J-series frame: transport-layer protection of the J-header and
    // transport MIC, message-layer encryption/MIC of the tactical payload.
    // Throws std::invalid_argument for malformed local inputs.
    std::vector<uint8_t> seal(const JSeriesHeader& jHeader,
                              const std::vector<uint8_t>& payload,
                              const SlotCoordinate& coordinate);

    // Verify and unseal an inbound wire frame. Every check is performed before
    // any state commit: a rejected frame leaves the replay window and CVLL
    // lifecycle exactly as they were.
    OpenResult open(const std::vector<uint8_t>& wire);

    // Reset window, key lifecycle and counters (e.g. on COMSEC re-key).
    void resetSecurityState();

private:
    OpenResult reject(OpenResult& result, RejectReason reason);

    EngineConfig config_;
    CvllManager keys_;
    SlidingReplayWindow window_;
    EngineStats stats_;
};

} // namespace link16
