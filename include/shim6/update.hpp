#pragma once

#include <cstdint>
#include <map>

#include "shim6/context.hpp"
#include "shim6/random.hpp"

namespace shim6 {

struct UpdateReceiveOutcome {
    Bytes acknowledgement;
    PacketEnvelope envelope;
    std::uint32_t request_nonce = 0;
    std::uint32_t generation = 0;
};

class LocatorUpdateEngine {
public:
    LocatorUpdateEngine(LocatorOwnershipCallback ownership, RandomSource& random,
                        Clock& clock);

    Result<Bytes> buildUpdateRequest(Context& context, const LocatorListOption& new_locators,
                                      std::uint32_t request_nonce = 0);

    Result<UpdateReceiveOutcome> handleUpdateRequest(Context& context,
                                                      const PacketEnvelope& packet);

    Status handleUpdateAcknowledgement(Context& context, const PacketEnvelope& packet);

    bool hasOutstandingRequest(std::uint32_t request_nonce) const;
    std::size_t outstandingCount() const { return outstanding_.size(); }

private:
    std::uint32_t nextRequestNonce();

    LocatorOwnershipCallback ownership_;
    RandomSource& random_;
    Clock& clock_;
    std::map<std::uint32_t, std::uint64_t> outstanding_;
};

} // namespace shim6
