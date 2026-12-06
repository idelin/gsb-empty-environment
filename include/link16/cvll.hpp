#pragma once

#include "types.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace link16 {

// Lifecycle state of a single CVLL generation (one rotation period).
enum class CvllState : uint8_t {
    Pending = 0,   // derived/loaded but not yet in use
    Active = 1,    // current period used for sealing
    Expired = 2,   // validity interval passed; frames outside the schedule rejected
};

struct CvllGeneration {
    KeyLayer layer = KeyLayer::Transport;
    uint32_t periodId = 0;
    std::array<uint8_t, kKeySize> cvll{};
    uint64_t validFrom = 0; // inclusive linear slot
    uint64_t validUntil = 0; // exclusive linear slot
    CvllState state = CvllState::Pending;
};

struct CvllRotationEvent {
    KeyLayer layer = KeyLayer::Transport;
    uint32_t oldPeriodId = 0;
    uint32_t newPeriodId = 0;
    uint64_t atLinearSlot = 0;
};

// One CVLL layer (transport or message) with deterministic per-period key
// derivation and a clock-driven Pending -> Active -> Expired lifecycle.
class CvllLayer {
public:
    CvllLayer(KeyLayer layer, const std::array<uint8_t, kKeySize>& rootKey,
              uint64_t rotationSlots);

    // Advance the layer clock to a linear slot. Rotates generations when the
    // schedule boundary is crossed and returns all emitted switch events.
    std::vector<CvllRotationEvent> advanceTo(uint64_t linearSlot);

    // Period id that the rotation schedule assigns to a linear slot.
    uint32_t expectedPeriod(uint64_t linearSlot) const;
    uint64_t rotationSlots() const;

    const CvllGeneration& active() const;
    const CvllGeneration* generation(uint32_t periodId) const;
    bool periodValidAt(uint32_t periodId, uint64_t linearSlot) const;
    std::array<uint8_t, kKeySize> keyForPeriod(uint32_t periodId) const;

    std::vector<CvllRotationEvent> drainEvents();
    void reset();

private:
    CvllGeneration makeGeneration(uint32_t periodId) const;
    CvllGeneration& ensureGeneration(uint32_t periodId);

    KeyLayer layer_;
    std::array<uint8_t, kKeySize> rootKey_;
    uint64_t rotationSlots_;
    uint32_t activePeriodId_;
    bool started_;
    std::vector<CvllGeneration> generations_;
    std::vector<CvllRotationEvent> pendingEvents_;
};

// Owns the independent transport and message CVLL layers and validates a
// frame's claimed period ids against the Epoch/Frame/Slot schedule.
class CvllManager {
public:
    CvllManager(const RootKeyMaterial& roots, uint64_t transportRotationSlots,
                uint64_t messageRotationSlots);

    std::vector<CvllRotationEvent> advanceClock(uint64_t linearSlot);
    void reset();

    CvllLayer& transport();
    CvllLayer& message();
    const CvllLayer& transport() const;
    const CvllLayer& message() const;

    // True only when both claimed period ids equal the schedule period for
    // `linearSlot`; this rejects expired-period and cross-period injection.
    bool checkPeriods(uint32_t transportPeriodId, uint32_t messagePeriodId,
                      uint64_t linearSlot) const;

    std::array<uint8_t, kKeySize> transportKey(uint32_t periodId) const;
    std::array<uint8_t, kKeySize> messageKey(uint32_t periodId) const;

private:
    CvllLayer transport_;
    CvllLayer message_;
};

} // namespace link16
