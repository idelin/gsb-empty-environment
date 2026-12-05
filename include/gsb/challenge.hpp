#pragma once

#include "gsb/types.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace gsb {

constexpr std::size_t kNonceSize = 16;
constexpr std::size_t kChallengeSize = 32;
constexpr std::size_t kDeviceKeySize = 32;
constexpr std::size_t kMacSize = 32;

using Nonce = std::array<uint8_t, kNonceSize>;
using Challenge = std::array<uint8_t, kChallengeSize>;
using DeviceKey = std::array<uint8_t, kDeviceKeySize>;
using Mac = std::array<uint8_t, kMacSize>;

// Full transcript bound into every SL2 MAC. Binding route + UUID + the
// single-session nonce + both challenges prevents cross-device and
// cross-session replay.
struct ChallengeTranscript {
    RouteString route = 0;
    Uuid uuid{};
    Nonce nonce{};
    Challenge host_challenge{};   // 32 random bytes from the host
    Challenge device_challenge{};  // 32 random bytes from the device
};

// Device -> host proof: HMAC-SHA256(K_device, domain-separated transcript).
Mac deviceResponseMac(const DeviceKey& key, const ChallengeTranscript& transcript);

// Host -> device proof (mutual authentication).
Mac hostResponseMac(const DeviceKey& key, const ChallengeTranscript& transcript);

enum class ChallengePhase : uint8_t {
    PendingDeviceResponse, // waiting for the device MAC
    DeviceProofVerified,  // device MAC valid; host proof issued
    MutualConfirmed,      // device confirmed the host proof; SL2 complete
    Rejected              // MAC verification failed
};

struct ChallengeSession {
    uint64_t session_id = 0;
    uint64_t sequence = 0;
    RouteString route = 0;
    Uuid uuid{};
    Nonce nonce{};
    Challenge host_challenge{};
    Challenge device_challenge{};
    Mac device_mac{};
    Mac host_mac{};
    ChallengePhase phase = ChallengePhase::PendingDeviceResponse;
};

struct ChallengeInitiation {
    uint64_t session_id = 0;
    Nonce nonce{};
    Challenge host_challenge{};
};

struct DeviceResponseResult {
    Mac host_mac{};
};

// Host-side SL2 challenge broker. Each begin() mints a fresh single-session
// nonce and host challenge; sessions are consumed on completion and can be
// invalidated wholesale (hot-unplug / sleep).
class Sl2ChallengeBroker {
public:
    explicit Sl2ChallengeBroker(RandomSource& random);

    Result<ChallengeInitiation> begin(RouteString route, const Uuid& uuid);

    // Verifies the device proof against `key`. On success issues the host
    // proof (returned) and moves the session to DeviceProofVerified.
    Result<DeviceResponseResult> submitDeviceResponse(
        uint64_t session_id,
        const DeviceKey& key,
        const Challenge& device_challenge,
        const Mac& device_mac);

    // Records the device's confirmation of the host proof (mutual step).
    Status confirmMutual(uint64_t session_id);

    const ChallengeSession* session(uint64_t session_id) const;

    // Invalidates (drops) every session bound to `route`; returns count.
    std::size_t invalidateForRoute(RouteString route);

    // Invalidates all sessions (sleep / reset); returns count.
    std::size_t invalidateAll();

    std::size_t activeSessionCount() const { return sessions_.size(); }

private:
    ChallengeSession* findSession(uint64_t session_id);

    RandomSource& random_;
    uint64_t next_session_id_ = 1;
    uint64_t next_sequence_ = 0;
    std::vector<ChallengeSession> sessions_;
};

} // namespace gsb
