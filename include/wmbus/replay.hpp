#pragma once

#include "wmbus/types.hpp"

#include <cstdint>

namespace wmbus {

// Per-device 32-bit MCR replay/rollback/wrap guard.
//
// The window tracks the highest authenticated counter and a 64-bit bitmap of
// recently accepted counters below it. `admit()` is the only mutation path
// and must be called ONLY after the AFL MAC has been verified. It is atomic
// in the sense that a rejected counter never changes state.
//
// Once MCR == 0xFFFFFFFF has been accepted, the guard locks itself: every
// later counter (including a wrapped-to-zero reuse) is rejected until
// `reset()` is invoked by a re-key / re-pairing event.
class McrWindow {
public:
    explicit McrWindow(unsigned windowSize = 32);

    bool initialized() const { return initialized_; }
    bool wrapLocked() const { return wrapLocked_; }
    std::uint32_t highest() const { return highest_; }
    unsigned windowSize() const { return windowSize_; }

    // Checks and, on acceptance, updates the window. Returns Err::Ok or one
    // of McrDuplicate / McrRollback / McrWrapLocked.
    Err admit(std::uint32_t mcr);

    // Clears all state (new key pairing / new KeyVersion activation).
    void reset();

    struct Counters {
        std::uint64_t accepted = 0;
        std::uint64_t duplicates = 0;
        std::uint64_t rollbacks = 0;
        std::uint64_t wrapRejects = 0;
    };

    const Counters& counters() const { return counters_; }

private:
    unsigned windowSize_;
    bool initialized_ = false;
    bool wrapLocked_ = false;
    std::uint32_t highest_ = 0;
    // Bit d (1ULL << d) set means counter (highest_ - d) was accepted.
    // Bit 0 always corresponds to highest_ itself.
    std::uint64_t seenMask_ = 0;
    Counters counters_;
};

} // namespace wmbus
