#pragma once

#include <cstdint>
#include <functional>
#include <map>

#include "shim6/context.hpp"
#include "shim6/random.hpp"
#include "shim6/validator.hpp"

namespace shim6 {

struct HandshakePacket {
    Bytes shim;
    PacketEnvelope envelope;
};

struct R1Acceptance {
    Bytes i2;
    PacketEnvelope envelope;
    ValidatorToken validator;
};

struct I2Acceptance {
    Bytes r2;
    PacketEnvelope envelope;
    Context context;
};

class HandshakeInitiator {
public:
    HandshakeInitiator(RandomSource& random, Clock& clock,
                       LocatorOwnershipCallback ownership);

    Result<HandshakePacket> createI1(const Ipv6Address& local_ulid,
                                    const Ipv6Address& peer_ulid,
                                    const LocatorListOption& local_locators);

    Result<R1Acceptance> acceptR1(const PacketEnvelope& packet);
    Result<Context> acceptR2(const PacketEnvelope& packet);

    std::size_t pendingCount() const { return pending_.size(); }

private:
    struct PendingSession {
        Ipv6Address local_ulid;
        Ipv6Address peer_ulid;
        std::uint64_t local_tag = 0;
        std::uint32_t initiator_nonce = 0;
        std::uint32_t responder_nonce = 0;
        std::uint64_t responder_tag = 0;
        LocatorListOption local_locators;
        LocatorListOption peer_locators;
        ValidatorToken validator;
        bool i2_sent = false;
    };

    std::uint64_t allocateTag();
    std::uint32_t allocateNonce();
    Result<PendingSession*> findPending(std::uint32_t initiator_nonce,
                                        const UlidPair& pair);

    RandomSource& random_;
    Clock& clock_;
    LocatorOwnershipCallback ownership_;
    std::map<std::uint32_t, PendingSession> pending_;
};

class HandshakeResponder {
public:
    using LocalLocatorProvider =
        std::function<LocatorListOption(const Ipv6Address& local_ulid)>;

    HandshakeResponder(ValidatorAuthority& authority, Clock& clock,
                       LocatorOwnershipCallback ownership,
                       LocalLocatorProvider local_locator_provider,
                       RandomSource& random, std::size_t context_capacity = 1024);

    Result<HandshakePacket> handleI1(const PacketEnvelope& packet);
    Result<I2Acceptance> handleI2(const PacketEnvelope& packet);

    ContextTable& contexts() { return contexts_; }
    std::uint64_t i1Count() const { return i1_count_; }
    ValidatorAuthority& authority() { return authority_; }

private:
    std::uint64_t allocateResponderTag();
    std::uint32_t allocateNonce();
    std::vector<Option> buildHandshakeOptions(const UlidPair& pair,
                                              const LocatorListOption* local_locators,
                                              const ValidatorToken* validator) const;

    ValidatorAuthority& authority_;
    Clock& clock_;
    LocatorOwnershipCallback ownership_;
    LocalLocatorProvider local_locator_provider_;
    RandomSource& random_;
    ContextTable contexts_;
    std::uint64_t i1_count_ = 0;
};

} // namespace shim6
