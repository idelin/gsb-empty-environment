#pragma once

#include <memory>
#include <string>
#include <vector>

#include "shim6/handshake.hpp"
#include "shim6/reap.hpp"

namespace shim6test {

inline shim6::Ipv6Address address(const std::string& text) {
    auto parsed = shim6::Ipv6Address::parse(text);
    if (!parsed.has_value()) {
        throw std::runtime_error("invalid test IPv6 address: " + text);
    }
    return *parsed;
}

inline const shim6::Ipv6Address kAliceUlid = address("2001:db8:a::1");
inline const shim6::Ipv6Address kAliceLocator1 = address("2001:db8:a::1");
inline const shim6::Ipv6Address kAliceLocator2 = address("2001:db8:a:1::10");
inline const shim6::Ipv6Address kAliceNewLocator = address("2001:db8:a:9::1");

inline const shim6::Ipv6Address kBobUlid = address("2001:db8:b::1");
inline const shim6::Ipv6Address kBobLocator1 = address("2001:db8:b::1");
inline const shim6::Ipv6Address kBobLocator2 = address("2001:db8:b:1::20");
inline const shim6::Ipv6Address kBobNewLocator = address("2001:db8:b:9::2");

inline const shim6::Ipv6Address kEvilLocator = address("2001:db8:c::9");
inline const shim6::Ipv6Address kVictimLocator = address("2001:db8:b:9::99");

inline shim6::Bytes testKey() {
    return shim6::fromHex("000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f");
}

struct FullHandshakeFixture {
    shim6::FixedClock clock{1'700'000'000ULL};
    shim6::FixedRandom alice_random{0x11111111U};
    shim6::FixedRandom bob_random{0x22222222U};
    shim6::Bytes key = testKey();
    shim6::ValidatorPolicy policy{120, 5, 4096};
    shim6::ValidatorAuthority authority{key, 0x01020304U, clock, policy};
    shim6::LocatorOwnershipCallback ownership =
        shim6::allowPrefixes({"2001:db8:a::/48", "2001:db8:b::/48"});
    shim6::LocatorListOption alice_locators{7, {kAliceLocator1, kAliceLocator2}};
    shim6::LocatorListOption bob_locators{9, {kBobLocator1, kBobLocator2}};
    shim6::HandshakeInitiator initiator{alice_random, clock, ownership};
    shim6::HandshakeResponder responder{
        authority, clock, ownership,
        [this](const shim6::Ipv6Address& claimed) -> shim6::LocatorListOption {
            if (claimed == kBobUlid) return bob_locators;
            return {};
        },
        bob_random, 16};

    struct Flow {
        shim6::Context alice;
        shim6::Context bob;
        shim6::HandshakePacket i1;
        shim6::HandshakePacket r1;
        shim6::R1Acceptance i2;
        shim6::I2Acceptance r2;
    };

    Flow runFullHandshake() {
        auto i1_result = initiator.createI1(kAliceUlid, kBobUlid, alice_locators);
        if (!i1_result.ok()) throw std::runtime_error("I1 failed: " + i1_result.message());
        Flow flow;
        flow.i1 = i1_result.take();

        auto r1_result = responder.handleI1(flow.i1.envelope);
        if (!r1_result.ok()) throw std::runtime_error("R1 failed: " + r1_result.message());
        flow.r1 = r1_result.take();

        auto i2_result = initiator.acceptR1(flow.r1.envelope);
        if (!i2_result.ok()) throw std::runtime_error("I2 failed: " + i2_result.message());
        flow.i2 = i2_result.take();

        auto r2_result = responder.handleI2(flow.i2.envelope);
        if (!r2_result.ok()) throw std::runtime_error("I2 processing failed: " + r2_result.message());
        flow.r2 = r2_result.take();

        auto alice_result = initiator.acceptR2(flow.r2.envelope);
        if (!alice_result.ok()) throw std::runtime_error("R2 acceptance failed: " + alice_result.message());
        flow.alice = alice_result.take();
        flow.bob = flow.r2.context;
        return flow;
    }
};

inline shim6::PacketEnvelope envelope(const shim6::Ipv6Address& source,
                                      const shim6::Ipv6Address& destination,
                                      const shim6::Bytes& shim) {
    return shim6::PacketEnvelope{source, destination, shim};
}

} // namespace shim6test
