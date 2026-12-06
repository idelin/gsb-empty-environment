#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

#include "bacnet/clause24/bytes.hpp"
#include "bacnet/clause24/result.hpp"

namespace bacnet::clause24 {

// Clock source in whole seconds.  Production code uses systemClockSeconds();
// tests inject a deterministic fake clock.
using ClockFn = std::function<std::uint32_t()>;

std::uint32_t systemClockSeconds();

// One provisioned Clause 24 key set: a 128-bit AES key and a 256-bit HMAC
// key.  KeyIdentifier (wire u16) selects within a KeyRevision generation.
struct KeySet {
    std::uint16_t keyIdentifier = 0;
    std::array<Byte, 16> aesKey{};
    std::array<Byte, 32> hmacKey{};
};

enum class KeyLookupStatus {
    FoundActive,   // current generation
    FoundLegacy,   // previous generation still inside its grace period
    Revoked,       // previous generation past grace (permanently disarmed)
    NotFound       // unknown revision / key identifier / dropped generation
};

struct KeyLookup {
    KeyLookupStatus status = KeyLookupStatus::NotFound;
    const KeySet* key = nullptr;

    bool found() const {
        return status == KeyLookupStatus::FoundActive ||
               status == KeyLookupStatus::FoundLegacy;
    }
    bool legacy() const { return status == KeyLookupStatus::FoundLegacy; }
};

// Holds exactly two KeyRevision generations: the active (newest) generation
// and the previous generation during its grace window.  Rotation is strictly
// monotonic: installing a revision <= the current one is rejected as a
// downgrade/duplicate.  Once the grace deadline passes the legacy generation
// is latched as revoked and can never be re-armed by moving the clock
// backwards.
class KeyRing {
public:
    explicit KeyRing(ClockFn clock = ClockFn{});

    // Install the first generation.  Must be called once before rotate().
    Status installInitial(std::uint8_t revision, std::vector<KeySet> keys);
    Status installInitial(std::uint8_t revision, KeySet key);

    // Rotate to a strictly newer revision.  The current generation becomes
    // legacy and remains accepted for `graceSeconds`; a pre-existing legacy
    // generation is dropped (only two generations are retained).
    Status rotate(std::uint8_t newRevision, std::vector<KeySet> keys,
                  std::uint32_t graceSeconds);
    Status rotate(std::uint8_t newRevision, KeySet key, std::uint32_t graceSeconds);

    // Resolve a wire (KeyRevision, KeyIdentifier).  May latch grace expiry.
    KeyLookup find(std::uint8_t revision, std::uint16_t keyIdentifier);

    // Immediately and permanently disarm the legacy generation.
    void revokeLegacyNow();

    bool hasCurrent() const { return hasCurrent_; }
    std::uint8_t currentRevision() const { return currentRevision_; }
    bool hasLegacy() const { return hasLegacy_; }
    bool legacyRevoked() const { return legacyRevoked_; }
    std::uint32_t graceDeadline() const { return graceUntil_; }
    std::uint32_t now() const;

private:
    using KeyMap = std::map<std::uint16_t, KeySet>;

    ClockFn clock_;
    bool hasCurrent_ = false;
    std::uint8_t currentRevision_ = 0;
    KeyMap currentKeys_;

    bool hasLegacy_ = false;
    std::uint8_t legacyRevision_ = 0;
    KeyMap legacyKeys_;
    std::uint32_t graceUntil_ = 0;
    bool legacyRevoked_ = false;
};

} // namespace bacnet::clause24
