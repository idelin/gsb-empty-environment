#ifndef SOMEIPSEC_SESSION_TRACKER_HPP
#define SOMEIPSEC_SESSION_TRACKER_HPP

#include <cstdint>
#include <map>

#include "someipsec/types.hpp"

namespace someipsec {

struct SessionKey {
    std::uint16_t serviceId;
    std::uint32_t clientId;

    bool operator<(const SessionKey& other) const noexcept {
        if (serviceId != other.serviceId) {
            return serviceId < other.serviceId;
        }
        return clientId < other.clientId;
    }
};

struct RpcSessionState {
    std::uint16_t lastSessionId = 0;
    bool seen = false;
};

struct SdSessionState {
    std::uint32_t freshnessHighWaterMark = 0;
    bool lastReboot = true;   // Equivalent to "no completed boot yet".
    bool seen = false;
};

// Per-(Service ID, Client ID) state machine.
//
// RPC Session ID handling follows the 16-bit wrapping rule: values start at
// 0x0001 and each accepted message increments by one, wrapping from 0xFFFF
// back to 0x0001.
//
// SD handling combines the 32-bit freshness counter with the Reboot flag.
// The freshness high-water mark is deliberately retained across reboots so
// that a pre-reboot counter cannot be replayed after the ECU restarts.
class SessionTracker {
public:
    Result<void> checkRpcSession(std::uint16_t serviceId,
                                 std::uint32_t clientId,
                                 std::uint16_t sessionId);

    Result<void> checkSdSession(std::uint32_t clientId, bool reboot,
                                std::uint32_t freshnessCounter);

    // Test/audit helpers.
    void reset() noexcept { rpcStates_.clear(); sdStates_.clear(); }
    bool hasRpcState(std::uint16_t serviceId,
                     std::uint32_t clientId) const;
    bool hasSdState(std::uint32_t clientId) const;

private:
    std::map<SessionKey, RpcSessionState> rpcStates_;
    std::map<std::uint32_t, SdSessionState> sdStates_;
};

}  // namespace someipsec

#endif
