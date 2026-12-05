#ifndef SOMEIPSEC_SECURITY_GATEWAY_HPP
#define SOMEIPSEC_SECURITY_GATEWAY_HPP

#include <cstdint>
#include <map>
#include <vector>

#include "someipsec/hmac_sha256.hpp"
#include "someipsec/sd_message.hpp"
#include "someipsec/session_tracker.hpp"
#include "someipsec/someip_header.hpp"
#include "someipsec/tp_reassembly.hpp"
#include "someipsec/types.hpp"

namespace someipsec {

// A service that a given Client ID is allowed to announce.
struct AuthorizedService {
    std::uint16_t serviceId;
    std::uint16_t instanceId;  // 0xFFFF authorizes every instance.

    bool operator<(const AuthorizedService& other) const noexcept {
        if (serviceId != other.serviceId) {
            return serviceId < other.serviceId;
        }
        return instanceId < other.instanceId;
    }
};

struct GatewayConfig {
    // Optional shared key used when no per-source key is registered.
    HmacKey preSharedKey;
    TpLimits tpLimits{};
};

struct ValidatedMessage {
    SomeIpHeader header;
    std::vector<Byte> datagram;  // Full reassembled, forwardable datagram.
    bool isServiceDiscovery;
    SdMessage sd;
};

class SecurityGateway {
public:
    explicit SecurityGateway(GatewayConfig config = GatewayConfig{});

    // Register the symmetric key used to authenticate one source ECU.
    void registerSource(std::uint32_t clientId, HmacKey key);

    // Add an OfferService policy entry for one source ECU.
    void authorizeOffer(std::uint32_t clientId, std::uint16_t serviceId,
                        std::uint16_t instanceId = 0xFFFFU);

    // Main entry point. Accepts one UDP/TCP SOME/IP datagram. TP fragments
    // return SecError::Ok with an empty datagram while reassembly is pending.
    Result<ValidatedMessage> processDatagram(const Byte* datagram,
                                             std::size_t size);

    std::size_t openTpStreamCount() const noexcept {
        return tpManager_.openStreamCount();
    }

    SessionTracker& sessionTracker() noexcept { return sessions_; }

private:
    Result<ValidatedMessage> validateComplete(
        SomeIpHeader header, const std::vector<Byte>& datagram);
    const HmacKey* lookupKey(std::uint32_t clientId) const noexcept;
    bool isOfferAuthorized(std::uint32_t clientId,
                           const SdEntry& entry) const;

    GatewayConfig config_;
    TpReassemblyManager tpManager_;
    SessionTracker sessions_;
    std::map<std::uint32_t, HmacKey> sourceKeys_;
    std::map<std::uint32_t, std::vector<AuthorizedService>> offerPolicy_;
};

// Compute the authentication tag for an SD datagram. The protected region
// is every byte except the trailing 32-byte tag: fixed SOME/IP header, SD
// header, Entries, Options and the 32-bit freshness counter.
Sha256Digest computeSdTag(const HmacKey& key, const Byte* protectedBytes,
                          std::size_t protectedSize);

}  // namespace someipsec

#endif
