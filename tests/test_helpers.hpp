#pragma once

#include "gsb/gsb.hpp"
#include "test_framework.hpp"

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace gsb_test {

// Deterministic entropy source (xorshift64*) so challenge material is
// reproducible and every session gets distinct bytes.
class ScriptedRng : public gsb::RandomSource {
public:
    explicit ScriptedRng(uint64_t seed = 0x9e3779b97f4a7c15ULL)
        : state_(seed == 0 ? 1 : seed) {}

    void fill(uint8_t* destination, std::size_t length) override {
        for (std::size_t i = 0; i < length; ++i) {
            state_ ^= state_ << 13;
            state_ ^= state_ >> 7;
            state_ ^= state_ << 17;
            destination[i] = static_cast<uint8_t>(state_ >> 32);
        }
    }

private:
    uint64_t state_;
};

inline gsb::Uuid deterministicUuid(uint8_t tag) {
    gsb::Uuid uuid{};
    for (int i = 0; i < 16; ++i) {
        uuid.bytes[static_cast<std::size_t>(i)] =
            static_cast<uint8_t>((tag * 31 + i * 7 + 0x10) & 0xFF);
    }
    return uuid;
}

inline gsb::DeviceKey deterministicKey(uint8_t tag) {
    gsb::DeviceKey key{};
    for (int i = 0; i < static_cast<int>(key.size()); ++i) {
        key[static_cast<std::size_t>(i)] =
            static_cast<uint8_t>((0xA0 + tag * 13 + i * 3) & 0xFF);
    }
    return key;
}

inline std::vector<uint8_t> makeDrom(const gsb::Uuid& uuid,
                                    const std::string& name = "GSB-Dock") {
    return gsb::DromBuilder().uuid(uuid).deviceName(name).build();
}

inline void checkMacEqual(const gsb::Mac& actual, const gsb::Mac& expected) {
    if (!gsb::constantTimeEquals(actual.data(), expected.data(),
                                actual.size())) {
        throw TestFailure("MAC comparison failed");
    }
}

#define GSB_CHECK_OK(expr)                                                                \
    do {                                                                                   \
        auto gsb_status_ = (expr);                                                         \
        if (!gsb_status_.ok()) {                                                           \
            std::ostringstream gsb_stream;                                                 \
            gsb_stream << "operation succeeded expected: " #expr " -> "                    \
                       << gsb::errorMessage(gsb_status_.error()) << " at "                 \
                       << __FILE__ << ':' << __LINE__;                                      \
            throw ::gsb_test::TestFailure(gsb_stream.str());                               \
        }                                                                                  \
    } while (0)

#define GSB_CHECK_ERROR(expr, expected_error)                                             \
    do {                                                                                   \
        auto gsb_status_ = (expr);                                                         \
        if (gsb_status_.ok()) {                                                            \
            std::ostringstream gsb_stream;                                                 \
            gsb_stream << "expected error " << gsb::errorMessage(expected_error)           \
                       << " but operation succeeded: " #expr << " at " << __FILE__ << ':'  \
                       << __LINE__;                                                        \
            throw ::gsb_test::TestFailure(gsb_stream.str());                               \
        }                                                                                  \
        if (gsb_status_.error() != (expected_error)) {                                     \
            std::ostringstream gsb_stream;                                                 \
            gsb_stream << "expected error " << gsb::errorMessage(expected_error)           \
                       << " but got " << gsb::errorMessage(gsb_status_.error())            \
                       << " for " #expr << " at " << __FILE__ << ':' << __LINE__;         \
            throw ::gsb_test::TestFailure(gsb_stream.str());                               \
        }                                                                                  \
    } while (0)

struct AttachedDevice {
    gsb::RouteString route = 0;
    gsb::Uuid uuid{};
    gsb::DeviceKey key{};
    std::vector<uint8_t> drom;
};

// Attaches a router with a valid DROM and provisions its 32-byte device key.
inline AttachedDevice attachDevice(gsb::ConnectionManager& manager,
                                   gsb::RouteString route, uint8_t tag,
                                   const std::string& name = "GSB-Dock") {
    AttachedDevice device;
    device.route = route;
    device.uuid = deterministicUuid(tag);
    device.key = deterministicKey(tag);
    device.drom = makeDrom(device.uuid, name);
    GSB_CHECK_OK(manager.attachRouter(device.drom, route));
    GSB_CHECK_OK(manager.registerDeviceKey(device.uuid, device.key));
    return device;
}

struct HandshakeArtifacts {
    uint64_t session_id = 0;
    gsb::Nonce nonce{};
    gsb::Challenge host_challenge{};
    gsb::Challenge device_challenge{};
    gsb::Mac device_mac{};
    gsb::Mac host_mac{};
};

// Drives the complete SL2 exchange as a simulated device holding `key`,
// including the independent device-side verification of the host proof.
inline HandshakeArtifacts runSl2Handshake(gsb::ConnectionManager& manager,
                                          gsb::RouteString route,
                                          const gsb::DeviceKey& key,
                                          gsb::RandomSource& device_rng) {
    HandshakeArtifacts artifacts;
    gsb::Result<gsb::ChallengeInitiation> initiation =
        manager.startSl2Challenge(route);
    GSB_CHECK_OK(initiation);
    artifacts.session_id = initiation.value().session_id;
    artifacts.nonce = initiation.value().nonce;
    artifacts.host_challenge = initiation.value().host_challenge;

    const gsb::Node* node = manager.node(route);
    GSB_CHECK(node != nullptr);

    device_rng.fill(artifacts.device_challenge.data(),
                    artifacts.device_challenge.size());

    gsb::ChallengeTranscript transcript;
    transcript.route = route;
    transcript.uuid = node->uuid;
    transcript.nonce = artifacts.nonce;
    transcript.host_challenge = artifacts.host_challenge;
    transcript.device_challenge = artifacts.device_challenge;

    artifacts.device_mac = gsb::deviceResponseMac(key, transcript);
    gsb::Result<gsb::DeviceResponseResult> response =
        manager.submitSl2DeviceResponse(artifacts.session_id,
                                        artifacts.device_challenge,
                                        artifacts.device_mac);
    GSB_CHECK_OK(response);
    artifacts.host_mac = response.value().host_mac;

    // The device independently recomputes the host->device proof.
    gsb::Mac expected_host_mac = gsb::hostResponseMac(key, transcript);
    checkMacEqual(artifacts.host_mac, expected_host_mac);

    GSB_CHECK_OK(manager.confirmSl2Mutual(artifacts.session_id));
    GSB_CHECK(manager.node(route)->sl2_verified);
    return artifacts;
}

} // namespace gsb_test
